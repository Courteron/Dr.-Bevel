# Guide du développeur de Bevel OS

Bevel OS est un petit système graphique pour **un ESP32-S3** (16 Mo de flash, PSRAM octale de 8 Mo) qui affiche du
**VGA 640×480 en 64 couleurs** à travers six résistances. Il tourne sur **ESP-IDF 5.5.3 / FreeRTOS** ; tout ce qui se voit
(fenêtres, widgets, navigateur, visionneuse, applications) est écrit en C dans ce dépôt, sans LVGL.
Ce guide explique comment le projet est organisé, comment le compiler et comment y ajouter du code.
Documents associés : `API-APPS.md` (écrire une application `.elf`), `PINS-APP.md` (le programme Pins),
`OS-REPORT.md` et `PERF.md` (conception et mesures), `NOTES.md` / `HANDOFF.md` (matériel).

## 1. Matériel

| Élément | Détail |
|---|---|
| Carte | ESP32-S3 N16R8 : 16 Mo de flash, 8 Mo de PSRAM octale |
| Vidéo (VGA, ou écran SPI par défaut au démarrage : voir `HARDWARE-SETUP.md`) | GPIO 4 / 5 (rouge), 6 / 7 (vert), 15 / 16 (bleu), 17 (H-sync), 18 (V-sync) : DAC à résistances, 2 bits par couleur |
| Entrées | clavier et souris **USB** sur le port natif (GPIO 19 / 20) |
| Console / flash | port **COM** (UART0, GPIO 43 / 44) à 2 Mbauds |
| Réservés | GPIO 0, 3, 45, 46 (straps de démarrage), 26–37 (flash et PSRAM) |
| Libres pour vos montages | 1, 2, 8, 9, 10–14, 21, 38–42, 47, 48 (liste exacte dans `main/hw.c`, tableau `s_pins`) |

Les GPIO 47 et 48 sont en **1,8 V** avec la PSRAM octale. Les broches 10 à 13 sont celles de la carte SD (modifiable dans `main/hw.h`).

**Disposition de la flash** (`partitions.csv`) : `nvs` 24 Ko, `phy_init` 4 Ko, `factory` (le firmware) 3 Mo à 0x10000,
`storage` (disque FAT de 12 Mo monté sur `/disk`) à 0x310000. Le firmware actuel occupe environ 2 Mo sur 3.

## 2. Installer l'environnement de développement (Windows)

1. **Git** et **Python 3** (cocher « Add to PATH »). Pilote USB-série de la carte si Windows ne la voit pas (CH343 / CP210x selon la carte).
2. **ESP-IDF 5.5.3** : installeur Espressif pour Windows, cible ESP32-S3. Il fournit le terminal **« ESP-IDF 5.5 PowerShell »**,
   le compilateur `xtensa-esp32s3-elf-gcc`, CMake, Ninja et `esptool`.
3. Récupérer le code (`git clone https://github.com/andrisgauracs/bevel-os` ou `bevel-os-source.zip`).
4. Dans « ESP-IDF 5.5 PowerShell » : `cd bevel-os` puis `.\tools\build_firmware.ps1` (premier build : 5 à 15 minutes, il
   télécharge `elf_loader` et `usb_host_hid`). Flasher : `.\tools\build_firmware.ps1 -Port COM5`.

Les fichiers `sdkconfig` et `sdkconfig.defaults` sont versionnés et déjà réglés (cible, flash 16 Mo, PSRAM octale,
table de partitions, console 2 Mbauds) : **n'exécutez jamais `idf.py set-target`**, et si vous changez la configuration
(`idf.py menuconfig`), relisez le diff de `sdkconfig` avant de le conserver.

Outils utiles : `idf.py build`, `idf.py -p COM5 flash`, `idf.py size-components` (taille par composant), `idf.py fullclean`.

## 3. Organisation du dépôt

```
main/        le système (voir §4) ; main/assets/ : polices, icônes, curseurs (générés par tools/assets/gen_assets.py)
apps/        applications chargeables (.c) et apps/bevel.h = l'API qu'elles voient ; apps/crt.c = point d'entrée ; apps/doom/
disk/        fichiers embarqués dans le firmware et recopiés sur le disque au démarrage (Apps/*.elf, Welcome.txt…)
tools/       bv.py (outil série), build_firmware.ps1, build_apps.ps1/.sh, flash.sh, tests (tools/tests/png)
docs/        la documentation
third_party/ doomgeneric (GPL v2)
```

### Les fichiers de `main/`
| Domaine | Fichiers | Rôle |
|---|---|---|
| Démarrage | `main.c` | initialisation, tâche graphique, commandes série spéciales (`perf`, `wins`, `cat`, `launch`…) |
| Vidéo | `vga.c`, `pie.S` | balayage VGA par le périphérique LCD, tampons de rebond, pointeur souris en sprite |
| Dessin | `gfx.c/.h`, `comp.c/.h` | primitives (rectangles, texte, `gfx_blit`), compositeur par rectangles endommagés |
| Fenêtres et widgets | `wm.c/.h`, `ui.c`, `menu.c`, `dlg.c`, `theme.h` | fenêtres, focus, clavier, boutons, listes, champs, curseurs, menus, boîtes de dialogue |
| Bureau | `shell.c`, `apps.c/.h` | bureau, barre des tâches, menu Bevel, **table des programmes** (`os_apps[]`) |
| Entrées | `usb_input.c`, `input.c/.h` | hôte USB HID, file d'événements, `ev_call()` |
| Programmes | `app_files.c`, `app_editor.c`, `app_misc.c` (visionneuse, terminal, réglages, tâches…), `apps_basic.c`, `app_net.c`, `app_browser.c`, `app_pins.c`, `app_pins_bus.c` | |
| Applications `.elf` | `app_loader.c` | chargeur ELF, **table de l'API** (`s_api`), suivi mémoire / fichiers / sockets / bus |
| Stockage | `storage.c`, `fsutil.c/.h` | partition FAT `/disk`, fichiers embarqués, utilitaires fichiers |
| Réseau | `net.c/.h` | Wi-Fi, `net_fetch()` HTTP/HTTPS |
| Matériel | `hw.c/.h` | broches, PWM, ADC, carte SD, I2C, UART, SPI ; `hw_sys_claim()` pour les broches que le système réserve |
| Écrans | `display.c/.h`, `lcd.c`, `vga.c` | choix VGA / écran SPI ST7796S au démarrage (NVS), taille d'écran variable `scr_w` × `scr_h`, pilote SPI |
| USB | `usb_input.c`, `usb_storage.c/.h` | clavier/souris HID et clés USB (`/usb`) |
| Joystick | `joystick.c/.h` | joystick analogique → pointeur |
| Réglages | `app_hwsettings.c` | Settings > Hardware (écran, joystick, clé USB) |
| Images | `png.c/.h`, `jpeg.c/.h`, `img_preview.c/.h` | décodeurs PNG et JPEG, `img_decode()`, fenêtre d'aperçu agrandi |
| Vidéo | `bvv.c/.h`, `video.c/.h` | format `.bvv` (décodeur sans dépendance), lecteur vidéo, bibliothèque, détection de clé USB : voir `VIDEO.md` |
| Série | `serial.c` | canal série à 2 Mbauds (captures d'écran, injection de touches, envoi de fichiers) |

## 4. Architecture

### Tâches et cœurs
* La **tâche graphique** et l'interruption de balayage VGA partagent le **cœur 1** (les séparer casse la synchronisation
  avec le faisceau, voir `PERF.md`). L'USB, le disque, le canal série, le réseau et les applications `.elf` tournent sur le **cœur 0**.
* **Règle : tout le code des fenêtres s'exécute dans la tâche graphique.** Une autre tâche (réseau, application) y accède
  par `ev_call(fn, arg)` (asynchrone) ou `ev_call_sync(fn, arg)` (attend la fin). Le navigateur charge ses pages dans une
  tâche `fetch` puis passe le résultat à `load_done()` par `ev_call()`.
* Ne bloquez jamais la tâche graphique (réseau, longues boucles, `vTaskDelay` long) : l'écran et la souris se figent.
  Utilisez `timer_add(période_ms, répéter, callback, arg)` ou une tâche à part.

### Affichage
* Format de pixel : **RGB222 sur un octet** (`RGB222(r,g,b)`, chaque composante 0 à 3). Le framebuffer fait 300 Ko en PSRAM.
* Rien ne dessine directement dans la PSRAM (goulot d'étranglement) : le compositeur peint les zones endommagées par bandes
  dans un tampon de 20 Ko en RAM interne, puis copie vers la PSRAM juste derrière le faisceau. Après un changement,
  appelez `ui_invalidate(widget)` plutôt que de dessiner vous-même.
* Texte et couleurs : `theme.h`, `gfx.h`. Les images 8 bits se blittent avec `gfx_blit(g, x, y, w, h, pixels, pas)`.

### Fenêtres et widgets
```c
window_t *w = wm_create("Titre", largeur, hauteur, WIN_DIALOG);   // WIN_RESIZABLE pour une fenêtre redimensionnable
w->icon = &icon16_computer;  w->user = ma_structure;  w->on_destroy = ma_fin;
widget_t *b = ui_button(w, x, y, 96, 24, "&Texte", mon_callback);  // & = raccourci Alt+lettre
ui_label, ui_textfield, ui_checkbox, ui_radio, ui_slider, ui_listview(+ui_listview_columns), ui_canvas(zone dessinée à la main), ui_groupbox
wm_show(w);
```
Autres éléments : barre de menus (`wm_set_menubar`, `menu_item_t`), `msgbox()`, `inputbox()`, `file_dialog()`, `timer_add()`,
`wm_busy(true)` (sablier), `wm_close()`, `wm_activate()`. Un `ui_canvas` reçoit `paint`, `key` et `mouse` : voir la zone
d'affichage du navigateur ou de la visionneuse (`app_misc.c`). Le plus simple est de lire `app_pins.c` (une fenêtre complète
en 200 lignes) et la « Widget Gallery » du système.

### Ajouter un programme intégré (pas à pas)
1. Créer `main/app_exemple.c` avec `void app_exemple(const char *arg)` qui crée la fenêtre (modèle : `app_pins.c`). Une instance
   unique se fait avec un pointeur statique : `if (s_p) { wm_activate(s_p->win); return; }`.
2. Déclarer la fonction dans `main/apps.h`.
3. Ajouter une ligne à `os_apps[]` dans `main/apps.c` : `{"Nom", "&Libellé de menu", &icon16_xxx, &icon32_xxx, app_exemple, APP_ON_DESKTOP}`
   (`APP_IN_PROGRAMS` : sous-menu Programmes ; `APP_HIDDEN` : ni menu ni bureau, ouvert par type de fichier).
4. Ajouter `"app_exemple.c"` à `main/CMakeLists.txt` et, si besoin, les composants ESP-IDF dans `REQUIRES`.
5. Compiler et flasher. Association à un type de fichier : `os_open_file()` dans `app_files.c`.

## 5. Stockage
* `/disk` : partition FAT de 12 Mo en flash (usure répartie), formatée automatiquement si elle ne se monte pas. Les fichiers de
  `disk/` sont embarqués dans le firmware (`EMBED_FILES` dans `main/CMakeLists.txt`) et recopiés par `storage.c` quand ils manquent
  ou quand le firmware change (`/disk/System/firmware.id`). Pour embarquer un nouveau fichier : l'ajouter à `EMBED_FILES` et une
  ligne `BUNDLED(Nom, "Nom.ext");` dans `storage.c`. Réglages : `/disk/System/settings.ini`.
* `/sd` : carte SD externe (SPI), montée à la demande par `hw_sd_mount()` / l'API `sd_mount()` / le programme Pins.
* Utilitaires (`fsutil.h`) : `fs_read_all()`, `fs_list()`, `fs_copy()`, `fs_delete()`, `fs_exists()`, `fs_join()`, `fs_ext()`, `os_open_file()`.

## 6. Les applications chargeables et l'API
Une application est un fichier C qui exporte `app_main(const bevel_api_t *os, const char *arg)`, compilé en ELF position-indépendant
(`tools/build_apps.ps1` / `.sh`), chargé en PSRAM par `elf_loader` et exécuté **dans sa propre tâche** avec un canevas privé.
Elle ne voit que la table de fonctions de `apps/bevel.h` et une petite bibliothèque C ; sa mémoire (`os->alloc`), ses fichiers,
ses sockets et ses bus sont suivis et libérés à sa fin. Une erreur dans son code devient une boîte d'erreur, le bureau continue ;
une application qui ne répond plus est signalée « not responding » et peut être terminée (Ctrl+Alt+Suppr).

**Ajouter une fonction à l'API**
1. Prototype **à la fin** de `bevel_api_t` dans `apps/bevel.h` ; incrémenter `BEVEL_API_VERSION`.
2. Fonction `api_xxx()` dans `main/app_loader.c`, avec les macros `ENTER` / `ENTER_R(valeur_d_erreur)` au début et `LEAVE` à la fin
   (elles retrouvent l'application courante et signalent au système qu'elle est dans un appel bloquant).
3. Adresse **à la fin** de la table `s_api` (même ordre que la structure).
4. Si la fonction ouvre une ressource, l'enregistrer dans `app_t` et la libérer dans la fonction de fin d'application (voir `socks`, `i2c_open`).
Ne jamais insérer au milieu de la structure : les anciennes applications cesseraient de fonctionner. Détail des fonctions
existantes : `API-APPS.md`.

## 7. Réseau
`net.c` gère le Wi-Fi (le programme **Network** enregistre un réseau, la radio ne démarre que si nécessaire : `net_boot()`),
et `net_fetch(url, &corps, &taille, type, …)` fait un GET HTTP/HTTPS en suivant les redirections. `net_fetch_soft()` coupe les
réponses trop longues au lieu d'échouer. Les téléchargements passent un par un (verrou interne) : navigateur et applications
se partagent le réseau. Les codes de retour négatifs ont un texte (`net_error_text()`). Les sockets TCP bruts sont dans
l'API des applications (`sock_*`).

## 8. Matériel (`hw.c`)
Une couche unique pour le programme Pins et pour l'API des applications : liste des broches autorisées, modes (entrée, pull-up,
pull-down, sortie, PWM sur LEDC, ADC1 en one-shot), carte SD en SPI2 sur `/sd`, et I2C (nouveau pilote maître), UART 1 et 2, SPI3.
Une broche prise par un bus est marquée « in use » (`s_owner[]`) et n'est plus proposée en GPIO. Tout est protégé par un mutex :
on peut appeler `hw_*` depuis la tâche graphique comme depuis une application.

## 9. Le navigateur (`app_browser.c`)
* Un seul exemplaire (`s_br`). Chargement en deux temps : `br_go()` lance la tâche `load_task` ; `load_done()` reçoit le résultat.
* Mise en page : un analyseur HTML simple produit une liste de **boîtes de texte** (`page_layout`, `lay_tag`, `lay_text`) et une liste
  de **liens**. Pas de CSS ni de JavaScript.
* **Mode Wayback** : programme « Wayback Machine ». Chaque adresse est recherchée dans l'API de disponibilité d'archive.org (capture la plus
  proche de la date choisie), puis la page est chargée au format brut `web.archive.org/web/<date>id_/<adresse>`. La page est ensuite
  **simplifiée** (`wb_simplify` : sans en-tête, scripts, styles, attributs, et seules les images PNG/JPEG sont gardées avec leur taille ; plafonnée à 400 Ko) pour tenir en mémoire.
  Dates acceptées : `2005-06-15`, `15.06.2005`, `2005`.
* **Images PNG et JPEG** : une adresse qui renvoie un PNG ou un JPEG, ou un fichier local `.png` / `.jpg` / `.jpeg`, s'affiche comme une
  « page image » (`br_show_image`) réduite à la largeur de la fenêtre et défilante.
* **Miniatures** : dans une page, chaque `<img>` dont le `src` finit par `.png`, `.jpg`, `.jpe` ou `.jpeg` reçoit une boîte de mise en page
  (la taille annoncée par `width`/`height`, réduite à 100 × 100 au plus, sinon 100 × 100). Une tâche (`thumb_task`) charge ensuite les images
  une par une (1 Mo au plus chacune ; en mode Wayback depuis l'archive, forme `web/<date>im_/<adresse>`), les décode pour tenir dans
  100 × 100 et la page est remise en page au plus toutes les 0,7 s à mesure que les miniatures arrivent (numérotation des liens inchangée :
  le lien sélectionné et le défilement restent en place). Un clic sur une miniature ouvre l'**aperçu agrandi** (`img_preview.c`) : la miniature
  agrandie s'affiche aussitôt, l'image complète est chargée en tâche de fond ; boutons « Open picture » (ouvre l'image comme page),
  « Open link » (le lien qui entoure la miniature, s'il y en a un) et « Close ». Ctrl+clic ou Maj+clic suit directement le lien.
  Une image qui n'a pas pu être chargée redevient un `[texte alternatif]` qui ouvre l'image. Menu *File > Show pictures* : active ou coupe les
  miniatures (Échap les arrête). Au plus 48 miniatures par page. Les images sans extension reconnue (adresses dynamiques) restent du texte.

## 10. Les images (`png.c`, `jpeg.c`, `png.h`)
`img_decode(données, taille, largeur_max, hauteur_max, couleur_de_fond, &img)` décode un PNG ou un JPEG, **le réduit (jamais agrandi)** pour qu'il tienne dans
la taille demandée et le rend en **RGB222** tramé. Le décodage est « en flux » : la ROM de l'ESP32 (`tinfl`) décompresse par blocs de 32 Ko, une
ligne est dé-filtrée à la fois et la réduction se fait au vol (moyenne par boîte). La mémoire utilisée dépend donc de la taille **de sortie**,
pas de celle de l'image : un PNG de plusieurs mégapixels passe tant que le fichier tient en mémoire (2 Mo dans le navigateur, 6 Mo dans la visionneuse).
Pris en charge : tous les types de couleur et profondeurs (1 à 16 bits), palettes, transparence (mélangée avec le fond), fichiers tronqués
(affichage partiel). **Non pris en charge : PNG entrelacés (Adam7), GIF.**

**JPEG (`jpeg.c`)** : JPEG de base et **progressifs**, niveaux de gris ou YCbCr (tous les sous-échantillonnages), intervalles de redémarrage,
fichiers tronqués (image partielle ; un progressif donne alors une image floue mais entière). Refusés avec un message : CMYK, 12 bits,
codage arithmétique, sans perte. L'orientation EXIF est ignorée. Le décodeur sait décoder **à l'échelle 1/8, 1/4, 1/2 ou 1/1** : chaque bloc 8 × 8
est transformé par une IDCT k × k (k = 1 : la composante continue seule), donc une photo de 12 mégapixels devient une miniature de 100 × 100
sans calcul inutile. `img_decode()` choisit la plus petite échelle qui garde au moins autant de pixels que le résultat. Un JPEG de base est
décodé en flux (une rangée de blocs à la fois, mémoire indépendante de la taille) ; un JPEG progressif garde ses coefficients, mais
seulement les k × k plus basses fréquences de chaque bloc (plus un bit « non nul » par coefficient, nécessaire pour suivre les passes de
raffinement) : au plus 3 Mo, sinon l'échelle diminue et le résultat est plus petit. Testé sur PC contre Pillow/libjpeg : `tools/tests/jpeg/`.

Ajouter un format (GIF…) : écrire `xxx_decode()` avec la même signature de sortie (`img_t`), le reconnaître par ses premiers octets, et
ajouter une branche dans `img_decode()` ; le navigateur et la visionneuse l'utiliseront aussitôt (adapter le test `img_is_image()`).
Le décodeur PNG est testable sur PC : `tools/tests/png/README.md`.
Visionneuse : **Picture Viewer** (fichiers BMP, PNG et JPEG, zoom +/-, déplacement à la souris) et **Web Picture Viewer** (demande une adresse http/https).

## 11. Outils, tests et débogage
* **Canal série** : `python tools\bv.py daemon` tient le port COM (à lancer dans un terminal, avec `set BV_PORT=COM5`) ; ensuite
  `python tools\bv.py dump ecran.png` (copie d'écran exacte), `cmd "key ctrl+esc"` (touche injectée), `put local.txt /disk/Documents/local.txt`
  (envoi de fichier), `log 30` (30 dernières lignes du journal), `quit` (libérer le port avant un flash). Les commandes sont gérées par
  `handle_line()` dans `main/serial.c` et `os_serial_command()` dans `main/main.c` (`wins`, `perf`, `cat`, `launch NomDuProgramme`…).
  Nécessite `pyserial` (déjà dans l'environnement ESP-IDF).
* **Journal** : `ESP_LOGI(TAG, …)` apparaît dans `build/serial.log` quand le démon tourne, ou dans `idf.py -p COM5 monitor` (pas les deux en même temps).
* **Plantages** : dans une application `.elf`, boîte d'erreur ; dans le code du système, le système redémarre et le journal contient la pile
  (`Guru Meditation`). Décoder les adresses avec `xtensa-esp32s3-elf-addr2line -e build\vga_os.elf <adresses>`.
* **Tests PC** : les décodeurs PNG (`tools/tests/png`) et JPEG (`tools/tests/jpeg/test_jpeg.py`), la mise en page des miniatures du navigateur
  (`tools/tests/browser/layout_test.c`, qui inclut `app_browser.c` tel quel avec quelques bouchons). Pour tout code qui ne touche pas au matériel (analyse de texte, calculs), la même
  méthode marche : compiler la fonction avec `gcc` et un petit `main`.
* **Mémoire** : `heap_caps_get_free_size(MALLOC_CAP_INTERNAL)` (RAM interne, rare : tampons DMA, piles, pilotes) et `MALLOC_CAP_SPIRAM` (PSRAM, abondante).
  Les gros tampons vont en PSRAM (`heap_caps_malloc(n, MALLOC_CAP_SPIRAM)`) ; les tampons DMA en RAM interne (`MALLOC_CAP_DMA`).

## 11b. Écrans, clés USB et joystick (voir `HARDWARE-SETUP.md`)
* **Choix de l'écran** : `display_early_init()` (premier appel de la tâche graphique) lit la clé NVS `bevel/display` ; `vga_init()` démarre soit le signal VGA,
  soit `lcd_init()`. La taille logique de l'écran est `scr_w` × `scr_h` (macros `SCR_W`, `SCR_H`) : **utilisez-les, pas `VGA_W`/`VGA_H`**, qui restent la
  taille maximale et le **pas des lignes du framebuffer** (640 octets quelle que soit la taille d'écran). Le compositeur dessine comme avant dans le
  framebuffer et, en mode SPI, `lcd_push()` convertit chaque bande modifiée en RGB565 et l'envoie ; le pointeur est un sprite dessiné pendant la conversion
  (`lcd_cursor_*`, appelés par les fonctions `vga_cursor_*`). Ajouter un autre écran = un autre `xxx.c` avec `xxx_init()` / `xxx_push()` et une valeur de `disp_kind_t`.
* **Clés USB** : `usb_storage.c` installe le pilote de classe de stockage de masse (`usb_host_msc`, composant téléchargé au premier `idf.py build`), monte la clé
  en `/usb` (FATFS) et la démonte au débranchement ou à l'éjection. Les chemins `/usb/...` sont acceptés par `app_path()` (applications) et par Files.
* **Joystick** : `joystick.c` lit deux entrées ADC et deux boutons (broches réservées par `hw_sys_claim`), et injecte le mouvement avec `input_mouse_abs()` et
  `input_mouse_buttons()` comme le ferait une souris. Désactivé par défaut.

## 12. Pièges connus
* **Taille d'écran** : ne jamais supposer 640 × 480 ; une fenêtre plus grande que l'écran est réduite à sa taille.
* **Bloquer la tâche graphique** : l'écran se fige. Toute attente longue va dans une tâche ou un timer.
* **Appeler de l'interface depuis une autre tâche** : utiliser `ev_call()`.
* **Pile des tâches** : la tâche réseau a 8 Ko ; les gros tampons se mettent sur le tas, pas sur la pile.
* **PSRAM lente en écriture** (≈ 35 Mo/s, partagée avec l'écran) : préférer des tampons internes pour les écritures fréquentes.
* **Broches** : ne pas modifier les broches VGA et USB ; 47/48 sont en 1,8 V ; 3,3 V maximum et 40 mA par broche.
* **`idf.py set-target`** : à ne jamais lancer (régénère `sdkconfig`).
* **Table de l'API** : toujours ajouter à la fin (§6).
* **Fins de ligne** : les scripts `.sh` doivent rester en LF.
* **Composants téléchargés** : le premier `idf.py build` a besoin d'internet (`elf_loader`, `usb_host_hid`) ; `dependencies.lock` fixe leurs versions.

## 13. Idées pour la suite
Audio (ampli I2S, voir `API-APPS.md` §8) ; GIF ; PNG entrelacés ; orientation EXIF des JPEG ; images en mémoire cache entre deux pages ;
POST et en-têtes HTTP dans l'API réseau ; TLS sur les sockets ; lancement d'applications depuis la carte SD ; I2C/SPI en interruption.

## 14. Ajouts repris de la PR n° 5 et serveur FTP
Portés à la main dans cet arbre (la PR vise une autre carte, l'ESP32-P4 ; son architecture n'est pas reprise).

* **Accents et claviers.** Le texte est en **UTF-8** ; les polices ont 171 glyphes (ASCII + lettres accentuées latines, `font_glyph_index[256]`
  donne la ligne des tables pour un point de code Latin-1). `gfx_glyph / gfx_glyphs / gfx_glyph_back` (gfx.c) parcourent le texte glyphe par
  glyphe : toute fonction qui déplace un curseur ou coupe un texte doit les utiliser (champs de saisie, éditeur et terminal le font). La
  « grande police » de l'écran SPI est conservée. Les touches : `event_t.chs` contient le texte tapé (1 à 5 octets UTF-8, vide pour un
  raccourci) ; `ch` reste le premier octet. Dispositions dans `tools/layouts/*` (extraits de xkb), tables générées par
  `python tools/gen_layouts.py` → `main/layout_gen.c` : US, United Kingdom, German, French, Spanish, Swiss German, Swiss French, avec touches
  mortes (^ ¨ ` ´ ~) et AltGr (`MOD_RALT`). Choix : *Settings > Keyboard > Layout* (liste déroulante), mémorisé par **nom** (`kbd_layout=` de
  settings.ini). Polices : `tools/assets/` (`add_accents.py`, `gen_assets.py`). Noms de fichiers FAT en UTF-8
  (`CONFIG_FATFS_API_ENCODING_UTF_8=y`). Le navigateur affiche les accents (entités HTML Latin-1 et UTF-8 ; le reste est ramené à l'ASCII).
* **Liste déroulante** : `ui_dropdown(win, x, y, w, get)`, `ui_dropdown_set_count`, `ui_dropdown_select`, `ui_dropdown_sel` (ui.c, même modèle de données
  que `ui_listview`). Voir la galerie de composants (`apps_basic.c`).
* **Files** : bouton Up, **barre de chemin cliquable** (chaque dossier est un bouton), bouton Refresh ; dans les boîtes Ouvrir/Enregistrer, *Open* sans
  nom tapé entre dans le dossier sélectionné. **Terminal** : complétion par Tab, noms exacts.
* **Horloge (`clock.c`)** : fuseaux horaires (chaînes POSIX TZ, heure d'été comprise) et **heure réseau SNTP** (`pool.ntp.org`) demandée dès que le Wi-Fi a une
  adresse (`clock_net_up()` depuis net.c). La barre des tâches affiche l'heure réelle une fois connue, sinon la durée de fonctionnement. Réglages :
  *Settings > Clock…* (`tz=`, `ntp=` dans settings.ini). Sans pile, l'heure est perdue à chaque mise hors tension.
* **Serveur FTP (`ftpd.c`, fenêtre `app_ftp.c`, programme « FTP Server »)** : accéder aux fichiers par Wi-Fi depuis un PC (FileZilla, Explorateur Windows,
  `ftp`, WinSCP). Un client à la fois, **mode passif** (PASV/EPSV), binaire, noms UTF-8, reprise (REST), RETR/STOR/APPE/DELE/MKD/RMD/RNFR/RNTO/LIST/NLST/SIZE/MDTM.
  Racine virtuelle `/` = un dossier par volume monté (`disk`, `usb`, `sd`), rien d'autre n'est accessible ; les racines de volumes ne peuvent être ni
  créées, ni supprimées, ni renommées. **Identifiant et mot de passe obligatoires** (pas d'accès anonyme), 3 échecs ferment la session (1 s de délai
  chacun). Pas de chiffrement : réseau de confiance seulement. Réglages `ftp=`, `ftp_user=`, `ftp_pass=` de settings.ini (le mot de passe y est en clair,
  sur la partition /disk). Port 21. Mémoire : une tâche de 6 Ko et un tampon de 16 Ko en PSRAM pendant un transfert.
* **Écran au démarrage** : voir `HARDWARE-SETUP.md` (SPI par défaut ; BOOT dans les 30 premières secondes = VGA pour la session).
* **Tests PC** : `tools/tests/input` (claviers, par le vrai `input.c`), `tools/tests/clock`, `tools/tests/ftp/test_ftp.py` (serveur FTP contre le client
  Python, avec ASan/UBSan), `tools/tests/browser`, `tools/tests/jpeg`, `tools/tests/bvv`. Les en-têtes ESP-IDF factices sont dans `tools/tests/stubs`.
