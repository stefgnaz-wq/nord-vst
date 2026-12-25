# CLAUDE.md — nord-vst

Plugin personnel, jamais distribué, reproduisant le workflow du **Nord Electro 6**.
Deux sections : Piano et Sample. Le son vient de contenu Nord décodé et de
routines du firmware Nord portées en C++ ; aucune DSP n'est inventée ici.

Cible : un **hybride assumé**. L'Electro avait été choisi le 2026-08-14 pour la
contiguïté de son panneau — une découpe, pas de raccord — et ce motif est mort
le 2026-08-15, quand le vocabulaire s'est mis à dessiner chaque élément en code.
Les effets viennent du Stage, une chaîne par couche ; depuis le 2026-08-17 la
référence de design est le **Nord Stage 4**, sur quatre photos de panneau
fournies par l'utilisateur. Le panneau est **composé, pas découpé**. Critère
d'acceptation énoncé par l'utilisateur : **le plugin doit ressembler à un vrai
synthé hardware Nord.**

## Portée

La destination est **un instrument jouable**, pas un exercice de DSP. Chaque
bloc d'effets de `docs/effects-spec.md` est déjà couvert, mieux, par un plugin
que l'utilisateur possède (UAD Waterfall, Lexicon 224, Galaxy Tape Echo, LA-2A,
Pultec, Rhodes Anthology).

Les effets du Stage sont **portés, pas réinventés** (ticket 21, décidé le
2026-11-27) : chaque routine du firmware passe en C++ direct depuis nd-matrix-1,
dans l'ordre de ses opérations, tenue à ses vecteurs golden
(`tests/fx_routines_test.cpp`) et identique au bit à ses stages
(`tests/fx_mod2_test.cpp`). C'est la règle des banques appliquée au son : la
source Nord, pas un équivalent. Une DSP qui ne porte pas une routine du
firmware demande une justification explicite.

Hors périmètre, tranché : section orgue, DSP du rotary, EXTERN, AUX KB.

**Le moteur ANALOG est dedans** depuis le 2026-11-29 (décision de
l'utilisateur, qui renverse l'exclusion du 2026-11-25) : la voix complète
du panneau SYNTH en mode ANALOG — OSCILLATORS, WAVEFORM SELECT, sélecteur
de mode, filtre, enveloppes, LFO, voix, arpégiateur — à côté du mode
SAMPLES, qui joue la Nord Sample Library. Même règle que les effets : port
des routines firmware de nd-matrix-1 ; une partie qui n'existe que dans
son moteur demande l'accord explicite de l'utilisateur, bloc par bloc.
Chemin balisé par la carte `.scratch/synth-analog/map.md`. L'import des
Programmes Stage lit déjà les champs d'une couche ANALOG
(`.scratch/ns4p-import/`).

**Le port du Wave 2** suit la même règle : routines de l'OS v1.24 portées en
C++, tenues aux goldens de `docs/research/data/wave2/`. Carte :
`.scratch/wave2-port/map.md`. Les tests `w2_*` lisent l'image
`content/wave2/bank0_CODE.bin` (gitignorée, jamais commitée) ; les outils de
`tools/wave2/` tournent avec `uv run --with unicorn`.

## Contenu

L'utilisateur veut **les banques Nord**, pas des équivalents. Des substituts ont
été proposés trois fois et refusés. Ne pas les reproposer : travailler la source
demandée, et si elle est bloquée, rapporter où est le mur.

État des formats dans `docs/references.md`. `.nsmp*` est décodé et vérifié par
`tools/nsmp_decode.py`, et `tools/nsmp_to_sfz.py` en sort du SFZ jouable.

`.npno` : **décodé** depuis le 2026-11-25 par `tools/npno_decode.py`, qui en
sort du WAV et du SFZ, boucles comprises. Le codec vient de nd-matrix-1 ; la
lecture des boucles et la génération 5.x sont un apport de ce projet. Les 22
fichiers du corpus passent `--check`. Le plugin les lit nativement depuis
`content/piano` (`source/npno/npno.hpp`, tenu au Python par le test
`npno_golden`). Sur les 6.x, choix de frappe et niveau suivent KB TOUCH et la loi
du firmware (`source/npno/touch.hpp`, test `npno_touch`), et TIMBRE y est le
gain par note du firmware (`source/npno/timbre.hpp`, test `npno_timbre`) ; sur les 5.x l'échelle
de vélocité reste une hypothèse, et ce qui reste non lu
est listé dans `docs/references.md`. L'ancien mur (`tools/npno_probe.py`) mesurait l'absence de
NW1, ce qui reste vrai : le codec piano est un autre codec.

## Avant d'écrire du code

- Analyse d'un son enregistré : partir de `C:\dev\patchprint`, pas de scripts
  jetables.
- Déduction d'un format binaire : lire la mémoire `jun6v-format-preset-decode`
  pour la méthode et les pièges. Elle vit sous le scope `C--dev`, donc elle **ne
  se charge pas** dans une session enracinée ici — l'ouvrir par chemin :
  `C:\Users\LEETJ\.claude\projects\C--dev\memory\jun6v-format-preset-decode.md`
  (`C:\dev\jun6v.py` n'existe pas ; c'est `C:\dev\jun6v-presets`).
- Quirks d'environnement et pièges déjà payés : `.remember/remember.md`.
- Worktree : `content/` est gitignoré, donc absent. Pointer une jonction vers
  `content/` du checkout principal. Ne jamais `cd` dans le checkout principal
  depuis une session de worktree : ça bascule son répertoire de travail. Le
  hook `git_guard` refuse `git add -A` : nommer les fichiers.

## Build, test, gate

- Tests seuls, comme le gate (`.claude/skills/gate/gate.ps1`) :
  `cmake -S . -B build-tests -G 'Visual Studio 18 2026' -DNORDVST_BUILD_PLUGIN=OFF`,
  `cmake --build build-tests --config Release --parallel`, puis
  `ctest --test-dir build-tests -C Release --output-on-failure`. Générateur
  multi-config : `--config` et `-C Release` sont obligatoires.
- **macOS (Apple Silicon)** : `cmake -S . -B build-tests -G Ninja -DCMAKE_BUILD_TYPE=Release
  -DNORDVST_BUILD_PLUGIN=OFF`, `cmake --build build-tests`, `ctest --test-dir build-tests`.
  Plugin : `-B build-plugin` sans l'option, cibles `NordVST_VST3`, `NordVST_AU`,
  `NordVST_Standalone`. Les intrinsics AVX2 passent par SIMDe (`source/simd.h`,
  seul point d'inclusion des intrinsics) ; le shim y remplace ce que SIMDe ne traduit
  pas au mot près : FMA fusionnées, conversions float→int hors plage (`0x80000000`),
  `min` / `max` (second opérande sur un NaN et entre deux zéros), arrondi au plus proche
  d'un double (moitiés vers le pair), MXCSR FTZ/DAZ sur FPCR.FZ. Les fonctions `float` de la libm passent par
  `source/cr_math.h` (double puis un arrondi) : le `sinf`/`exp2f`/`tanf` d'Apple
  diffère de l'UCRT. Restent hors d'atteinte : `fx_mod1`, `fx_mod2`, `fx_delay`, dont
  les goldens encodent le `sinf` UCRT des signaux de test et le `tanhf` UCRT du delay
  ANALOG (écarts d'un ulp).
  Le plugin installé ne remonte jamais jusqu'au dépôt (8 niveaux depuis
  `~/Library/Audio/Plug-Ins/…`) : il lit `~/Documents/Nord VST/Pianos` et `/Samples`,
  à lier vers `content/piano` et `content/samples`. Les banques d'usine publiques de Nord
  (Stage 4 Rev H, Electro 6 RevE : pianos, samples, programmes) suffisent pour le son,
  `npno_golden`, `nsmp_golden` et `nsmp_player` ; elles n'ont que la taille « Lrg » des
  pianos, donc les tests qui nomment « Med »/« XL » restent rouges. Les images
  d'OS n'ont pas de source publique. `content/rack/` (panneau de l'éditeur) non plus : sans les
  pièces Blender, `tools/draw_rack.swift` en dessine un de remplacement depuis `RackLayout.h`
  (commande en tête du fichier), à lancer avant `cmake`, qui l'embarque dans le plugin.
- Master n'avance que sur gate vert : skill `gate` (~45 min à froid, en tâche
  de fond). Un seul gate à la fois sur le worktree partagé : se coordonner
  avant de lancer.

## Méthode

**Tout commit de code passe `/code-review` puis `/simplify` avant d'être
commité**, constats corrigés ou écartés nommément. Le gate vert dit que rien
n'a cassé, pas que le code est juste : il ne remplace pas la revue. Sauté sur
six commits de suite les 2026-12-09/10 (KB TOUCH, TIMBRE, KB ZONE), parce que
la règle ne vivait que dans une mémoire ; la revue rétro a trouvé deux bugs
(zones des anciens projets relues comme codes, notes MIDI hors 21..108
muettes). Le hook `.claude/hooks/review_before_commit.py` la rappelle à chaque
`git commit` qui porte du code.

Déduire un format se fait **en balayant plusieurs fichiers**, jamais un seul.
Détail des pièges attrapés ainsi dans `.remember/remember.md`.

La même règle vaut pour les photographies, et elle a été enfreinte cinq fois :
plateau lu sur une ligne de scan, roulement sur une vue à plat, pli du nez sur
une photo de composant, grain choisi à l'œil, rayon de coin hérité d'une autre
pièce. **Aucun nombre de `tools/blender/` ne se règle sur un balayage jugé à
l'œil** — il sort d'un des instruments, qui rendent une distribution et pas une
lecture : `profile_check.py`, `grain_check.py`, `shadow_check.py`,
`panel_check.py`, `fader_check.py`, `rocker_check.py`, `sprite_check.py`,
`verify_assets.py`, `tone_check.py`. `knob_check.py` tourne depuis le 2026-08-19 — `pip install
scipy` — et confirme ce que `knob.py` construit : flûtes 36 contre 35,56
mesuré, et pointeur extérieur 0,96 pour une photo lisant 0,87 de la silhouette
(quartiles 0,87 .. 0,93). Ce qu'il ne mesure pas, il le déclare : la **largeur**
du pointeur est son angle mort, restée à 1,05 mm — 2× trop large — jusqu'à sa
mesure le 2026-08-21 (0,65 mm, en isolant le marqueur du spéculaire).

Et **aucune position du panneau ne se croit sans `tools/layout_check.py`**, qui
relit la punch list et trie chaque paire de rectangles d'encre en collision,
crowded, overflow, misaligned, orphan — et **hole**, le plus grand rectangle
d'une section qu'aucune encre n'atteint, seuil = le plus petit groupe du
panneau. Étalonné sur les photos du Stage 4 : le pire trou du matériel fait
~4 % d'une section. Un vérificateur qui rend PASS doit aussi
pouvoir dire ce qu'il n'a pas regardé : le sien a rendu PASS deux tours en ne
voyant ni les lampes ni la sérigraphie, et `painter_check.py --table` a passé sur
56 boutons cerclés de rouge jusqu'au ticket 20, parce qu'il demande « de l'encre
dans le rectangle » et non « le sprite atteint-il le bord ». Le subagent
`check-auditor` existe pour répondre à cette question sur un outil donné.

Trois habitudes qui font qu'un vert veut dire quelque chose, chacune payée le
2026-08-18 :

- **Un check se livre avec une entrée connue mauvaise.** Tant que son chemin
  d'échec n'a pas été observé, son vert ne prouve rien. Les deux hooks de
  `.claude/hooks/` n'ont valu quelque chose qu'après avoir été forcés à rendre 2
  sur un en-tête désynchronisé, puis 0 après restauration à l'octet.
- **Une constante partagée ne se retape pas.** `kSolidAlpha = 200` dans
  `PanelPainter.cpp` et `SOLID = 200` dans `tools/sprite_check.py` décident tous
  deux où finit la pièce et où commence son ombre. Si l'un bouge, le vérificateur
  mesure une frontière que le painter n'utilise pas — et il passe quand même,
  parce qu'il compare son modèle à lui-même. Que le painter émette son seuil.
- **Un artefact plus vieux que sa source fait mentir la vérification.** Le
  binaire de rendu avait onze minutes de retard sur `PanelPainter.cpp` : le
  premier rendu de contrôle du correctif montrait encore le défaut corrigé.
  Refuser de rendre quand l'exécutable précède ses sources : le hook
  `.claude/hooks/stale_binary.py` le fait pour `nordvst_panel_render`. La
  tôle `content/skin/rendered/panel.png` n'en fait pas partie : l'exe la lit
  sur disque au lancement (`PanelSkin::findDirectory`), donc une tôle
  régénérée n'impose pas de rebuild. Le 2026-08-19 elle était embarquée dans
  l'exe, et le rendu skinné blittait l'ancienne pendant que `sprite_check`
  lisait la neuve — et passait.

La chaîne complète — composer, vérifier la mise en page, émettre la maquette et
l'en-tête, rendre le plugin, comparer les deux — se lance par le skill
`panel-gate`. Elle rend le tableau mesuré, jamais le mot « ça passe ».

**L'artwork du manuel sert la mise en page, jamais la forme.** Le rayon de coin
a eu trois sources et trois réponses ; le dessin était la fausse. Ce qu'il sait
mieux que quiconque, ce sont les positions.

Durci le 2026-08-18 : il ne sert même plus la mise en page. Reproduire le crop
Electro a produit le panneau de Clavia, commutateurs SOURCE compris — que la
topologie par couche existe précisément pour supprimer. L'artwork est une
**source de métriques** (pas, gouttières, corps de texte) ; la mise en page est
écrite dans `tools/compose_panel.py`.

**La structure des sections est transcrite des photos, le packer ne choisit
plus rien** (2026-08-19). Les fonctions `ARRANGE` de `tools/compose_panel.py`
lisent chaque photo au niveau qu'elle tranche — quelle colonne, à côté de
quoi — et les positions restent calculées depuis pièces et clairances
mesurées. Toute retouche de section passe par ces fonctions, jamais par un
retour au packing : la recherche d'arrangement par `fit_columns` inversait son
résultat à chaque changement de contenu, ce qui est ce que veut dire un
résultat qui ne veut rien dire.

**Un niveau se lit sur cinq surfaces d'une même image, jamais sur une surface à
la fois.** `tools/tone_check.py` mesure corps, cap rouge, cap pâle, plaque et cap
noir dans un seul cadre. Calibrer une matière à la fois, chacune sur son propre
crop, a laissé deux fautes coexister pendant des mois : le rig 2,1x sombre et un
`spec` de 0,50, soit quatre fois le retour diffus d'un noir à 2,4 %. Le tableau
sortait alors à 1,38 / 1,36 / 1,33 / 0,94 / **0,32** — ce qui ressemble à une
courbe de contraste et n'en était pas une. Corrigé le 2026-08-19, les cinq lignes
sortent entre 0,99 et 1,01. Deux règles en restent : **une seule image, un seul
opérateur, toutes les surfaces**, et une cible qu'aucun crop de l'image de
référence ne reproduit n'est pas une cible — `button.py` visait 164/65/53 pour le
cap rouge là où le cadre donne 216/51/33 de toutes les façons de le découper.

**Et les photographies servent la forme, jamais la liste de fonctions.** Elles
disent à quoi ressemble un contrôle — un cap, un rocker, une colonne de lampes,
un knob et son anneau gradué. Ce qui est *sur* le panneau vient de
`docs/effects-spec.md` et de la portée de ce projet. Lu sur une photo du Stage,
le bloc AMP a reçu cinq knobs là où la spec en donne un.

**Le panneau du plugin est rendu, pas dessiné.** `tools/blender/panel.py` sort
la tôle depuis `panel_openings.json` — corps rouge, bandes grises 0.4 mm au
dessus, sérigraphie en relief, ouvertures percées — et `PanelSkin` blitte les
sprites par-dessus. Le dessin plat reste en repli et c'est lui que les
vérificateurs headless comparent. Deux pièges Blender payés le 2026-08-18 :
`primitive_cube_add(size=1.0)` couvre une unité et non deux, et
`transform_apply` opère sur la sélection. Détail dans `.remember/remember.md`.

**Un panneau ne se juge pas en entier.** À 2000 px de large, la moitié des
fautes est sous le seuil du regard : croper chaque section à l'échelle du rendu
depuis `panel_openings.json` et juger là. Sept tours de corrections ont porté
sur des défauts visibles en une seconde que la vue d'ensemble ne montrait pas.

Le **look-dev se fait dans le Blender ouvert**, via le MCP : juger une
géométrie, un matériau, un cadrage. Le headless ne sert qu'à regénérer les
assets d'une commande, parce que le build ne doit pas dépendre de l'état d'une
fenêtre. Recette de démarrage dans `.remember/remember.md`. Et tout défaut vu
sur un rendu de tôle se **diagnostique dans le Blender ouvert avant** toute
nouvelle régénération headless — la session du 2026-08-19 a payé deux
régénérations de plusieurs minutes pour un cadrage qu'un viewport montrait en
dix secondes.

Étalonner le test avant de croire un verdict : un test de soudure a produit un
faux négatif sur les boucles parce que les boucles Nord sont crossfadées.

## Agent skills

### Issue tracker

Issues et specs en markdown sous `.scratch/<feature>/`. Voir `docs/agents/issue-tracker.md`.

### Triage labels

Les cinq rôles canoniques, sans renommage. Voir `docs/agents/triage-labels.md`.

### Domain docs

Single-context : `CONTEXT.md` et `docs/adr/` à la racine **quand ils existent** —
ils sont créés à la demande, et leur absence ne se signale pas. Voir
`docs/agents/domain.md`.
