# Le programme « Pins » : code source et recompilation

Pins est un programme **intégré au firmware** (il utilise les widgets du système : listes, boutons, champs de texte).
Pour le modifier il faut donc **recompiler et reflasher le firmware** (environ 1 à 3 minutes de compilation une fois
l'environnement installé). Les programmes `.elf` (voir `API-APPS.md`) se recompilent en quelques secondes et s'envoient
sans reflasher, mais ils n'ont que le dessin libre et pas les widgets du système.

## Les fichiers

| Fichier | Rôle |
|---|---|
| `main/app_pins.c` | **Fenêtre principale** : liste des broches libres (mode, valeur, remarque), boutons *Mode >*, *Toggle*, *PWM…*, *SD card on/off*, et les boutons qui ouvrent les outils de bus |
| `main/app_pins_bus.c` | **Outils I2C, Serial et SPI** : une fenêtre chacun (champs, boutons, journal défilant) |
| `main/hw.c`, `main/hw.h` | **Le matériel** : liste des broches autorisées, GPIO, PWM, ADC, carte SD, pilotes I2C/UART/SPI. C'est aussi ce que l'API des applications `.elf` utilise |
| `main/apps.c`, `main/apps.h` | table des programmes (icône du bureau, entrée de menu) : la ligne `{"Pins", ...}` |
| `main/CMakeLists.txt` | liste des fichiers compilés (`app_pins.c`, `app_pins_bus.c`, `hw.c`) et des composants ESP-IDF |

Une copie de ces fichiers est dans le dossier `pins-app-source/` livré avec ce document (à recopier dans `main/` du
projet complet, `bevel-os-source.zip`).

## Comment c'est construit

* **Liste des broches** (`app_pins.c`, `pins_get()`) : un `listview` à 4 colonnes. `hw_pin_at(i)` donne le n° de GPIO
  de la ligne *i*, `hw_pin_mode()`, `hw_gpio_read()`, `hw_pwm_info()` et `hw_gpio_analog()` donnent mode et valeur.
  Un timer de 300 ms (`tick()`) rafraîchit l'affichage.
* **Boutons** : une fonction `b_xxx(widget_t *b, int code)` par bouton, créée avec `ui_button(w, x, y, largeur, hauteur,
  "&Texte", fonction)` (le `&` souligne la lettre du raccourci Alt+lettre). La structure du programme est retrouvée par
  `b->win->user`.
* **Outils de bus** (`app_pins_bus.c`) : chaque outil a sa structure (la première donnée est le journal `log_t`), une
  fenêtre `WIN_DIALOG` à instance unique, et ferme son bus dans `on_destroy`. `parse_hex()` lit les octets saisis en
  hexadécimal, `field_int()` lit un nombre dans un champ.
* **Règle d'or** : tout le code de fenêtre tourne dans la tâche graphique. Ne jamais y faire d'attente longue
  (une boucle de plusieurs secondes gèle l'écran) : utilisez un timer (`timer_add`) et traitez un peu à chaque appel.

## Modifications courantes

| Je veux… | Je modifie… |
|---|---|
| changer les broches de la carte SD | `HW_SD_MOSI/MISO/SCK/CS` dans `main/hw.h` |
| autoriser ou interdire une broche | le tableau `s_pins[]` dans `main/hw.c` (GPIO 4-7, 15-20 : VGA/USB, ne pas y toucher ; 0, 3, 45, 46 : straps de démarrage ; 26-37 : flash/PSRAM ; 43-44 : console) |
| changer les broches proposées par défaut dans un outil | les chaînes `"14"`, `"21"`, `"38"`… dans `pins_i2c_tool()`, `pins_serial_tool()`, `pins_spi_tool()` |
| ajouter un mode de broche | l'énumération `HW_*` et `hw_gpio_mode()` (`hw.c`), puis le tableau `s_mode_name[]` dans `app_pins.c` |
| ajouter un bouton à la fenêtre Pins | une fonction `b_xxx()` et une ligne `ui_button(...)` dans `app_pins()` ; agrandir la fenêtre dans `wm_create("Pins", largeur, hauteur, ...)` |
| ajouter un outil de plus (1-Wire, CAN…) | recopier `pins_i2c_tool()` dans `app_pins_bus.c`, ajouter les fonctions `hw_xxx` dans `hw.c/hw.h`, et un bouton dans `app_pins.c` |
| rendre l'outil disponible aux applications `.elf` | ajouter l'entrée à la fin de `bevel_api_t` (`apps/bevel.h`) et dans `main/app_loader.c` (voir `DEVELOPER-GUIDE.md`, §6) |

## Recompiler (Windows)

**Une seule fois : installer l'environnement**
1. Installer **Git** et **Python 3** (cocher « Add to PATH »).
2. Installer **ESP-IDF 5.5.3** avec l'installeur Espressif pour Windows (« ESP-IDF Tools Installer », version 5.5.x, cible
   ESP32-S3). Il crée le raccourci **« ESP-IDF 5.5 PowerShell »** : c'est dans ce terminal qu'on travaille.
3. Récupérer le projet : décompresser `bevel-os-source.zip` (ou `git clone https://github.com/andrisgauracs/bevel-os`
   puis appliquer `bevel-os-api2.patch` avec `git apply`).

**À chaque modification**
```powershell
cd C:\chemin\vers\bevel-os
.\tools\build_firmware.ps1                 # compile ; produit build\bevel-os-merged.bin
.\tools\build_firmware.ps1 -Port COM5      # compile puis flashe (COM5 = port COM de la carte, pas le port AUX)
```
Le premier build télécharge deux composants (`elf_loader`, `usb_host_hid`) et prend plus de temps ; les suivants ne
recompilent que ce qui a changé. **Ne jamais lancer `idf.py set-target`** (il régénère `sdkconfig`).

Sans le script : `idf.py build` puis `idf.py -p COM5 -b 921600 flash`. Pour flasher sans ESP-IDF, avec le fichier fusionné :
`python -m esptool --chip esp32s3 -p COM5 -b 460800 write_flash --flash_mode dio --flash_size 16MB --flash_freq 80m 0x0 bevel-os-merged.bin`.
Le disque interne (`storage`) n'est pas effacé par un flash.

**Si le flash échoue** : fermer tout ce qui tient le port (`python tools\\bv.py quit`, moniteur série), vérifier que c'est
le port COM (pas AUX), maintenir BOOT en appuyant sur RESET pour entrer en mode téléchargement.
**Si la compilation échoue** : lire la première ligne contenant `error:` ; une faute de frappe dans un `ui_button`
ou un nom de fonction oublié dans `hw.h` sont les causes les plus courantes. `.\tools\build_firmware.ps1 -Clean` repart de zéro.

## Tester sans reflasher à chaque essai
Le moyen le plus rapide d'essayer une idée de bus est de l'écrire d'abord comme **programme `.elf`** (`apps/I2cDemo.c` en est
un exemple) : `.\tools\build_apps.ps1 MonApp`, puis envoi par `python tools\bv.py put disk\Apps\MonApp.elf /disk/Apps/MonApp.elf`
(après `set BV_PORT=COM5` et `python tools\bv.py daemon`). Une fois au point, on peut en faire une fenêtre intégrée.
