# Matériel : écran SPI, joystick analogique, clé USB

Trois ajouts au système, tous réglables dans **Settings > Hardware…** (menu Bevel > Settings, bouton « Hardware… »).
Valeurs par défaut : **démarrage sur l'écran SPI (TFT ST7796S)**, joystick désactivé.

> Attention à la référence de l'écran : le lien de la carte LAFVIN parle d'un contrôleur **ST7796S** (3,5", 480 × 320, SPI,
> avec dalle tactile XPT2046). Un ST7789 ne fait pas 480 × 320. Le pilote livré est donc écrit pour le **ST7796S** ; si votre
> écran est vraiment un autre contrôleur, dites-le et on adapte `main/lcd.c` (la séquence d'initialisation).

## 1. Écran SPI 480 × 320 (ST7796S)

### Câblage (modifiable dans `main/display.h`)
| Écran | ESP32-S3 |
|---|---|
| VCC | 3,3 V |
| GND | GND |
| CS | GPIO 2 |
| RESET (RST) | GPIO 38 |
| DC / RS | GPIO 39 |
| SDI (MOSI) | GPIO 42 |
| SCK | GPIO 40 |
| LED (rétroéclairage) | GPIO 14 (ou directement 3,3 V : mettre `LCD_BL` à -1) |
| SDO (MISO) | non relié |
| T_CLK, T_CS, T_DIN, T_DO, T_IRQ (tactile) | non reliés : **le tactile n'est pas pris en charge** pour l'instant (le joystick ou la souris USB déplacent le pointeur) |

Fils courts (< 15 cm) ; l'horloge est à 40 MHz (`LCD_SPI_HZ`, à baisser à 20 MHz si l'image est bruitée).
Réglages d'orientation et de couleurs dans `display.h` : `LCD_MADCTL` (0xE8 ou 0x28 pour tourner de 180°), `LCD_INVERT` (1 si les couleurs
semblent en négatif).

### Choisir l'écran
* **Par défaut le système démarre sur l'écran SPI.** Pour utiliser le **VGA**, **appuyer sur le bouton BOOT (environ 0,2 s) dans les
  30 secondes qui suivent la mise sous tension** : la carte redémarre toute seule sur le moniteur VGA, **pour cette session seulement**
  (le drapeau est gardé en mémoire RTC à travers le redémarrage logiciel) ; la mise sous tension suivante revient à l'écran SPI.
  Ne pas maintenir BOOT pendant la mise sous tension ni pendant un reset : cela lance le mode téléchargement.
* **Settings > Hardware… > Screen used at start-up** change l'écran **par défaut** (mémorisé en NVS sous la clé `disp_def`, ancienne clé
  `display` ignorée : après la mise à jour, tout démarre sur le SPI). Lu **avant** le démarrage de la vidéo, donc pris en compte au
  redémarrage suivant. Par le port série : `python tools\bv.py cmd "display vga"` puis `cmd "display restart"`.
* Dans le mode SPI, le signal VGA n'est **pas** généré (les GPIO 4-7 et 15-18 restent inactifs). Les broches de l'écran apparaissent
  « in use » dans le programme Pins. L'outil **SPI…** de Pins n'est pas utilisable dans ce mode (même périphérique).

### Ce que l'écran 480 × 320 change
L'interface s'adapte à la taille de l'écran (bureau, barre des tâches, menus, fenêtres maximisées), mais **plusieurs fenêtres ont été
dessinées pour 640 × 480** (Pins 396 px de haut, navigateur 400 px…) : elles sont réduites à la taille de l'écran et leur bas peut être coupé.
Maximisez-les ou redimensionnez-les. Le rafraîchissement est plus lent qu'en VGA (un écran complet ≈ 60 ms) mais seules les zones modifiées
sont envoyées. Les 64 couleurs (2 bits par composante) sont conservées.

## 2. Joystick analogique → souris

### Câblage (module joystick à 2 axes + bouton, type KY-023)
| Joystick | ESP32-S3 |
|---|---|
| VCC (+5V) | **3,3 V** (jamais 5 V : l'entrée analogique ne supporte que 3,3 V) |
| GND | GND |
| VRx (axe X) | GPIO 1 |
| VRy (axe Y) | GPIO 2 (**pris par le CS de l'écran SPI** : le joystick ne démarre pas tant que l'écran SPI utilise cette broche, changer `JOY_PIN_Y`) |
| SW (bouton du joystick) | GPIO 8 → clic gauche (appui = relié à GND, résistance interne activée) |
| 2ᵉ bouton (facultatif) | GPIO 9 → GND : clic droit |

### Utilisation
* **Settings > Hardware… > Mouse from an analog joystick** : cocher, régler la vitesse, éventuellement « Flip X » / « Flip Y » si un axe est
  à l'envers, OK. Le joystick doit être **au repos** à ce moment : sa position centrale est mesurée (« Re-centre » pour recommencer).
* Zone morte de 12 % autour du centre ; petite déviation = déplacement fin, déviation maximale = rapide (la vitesse réglable multiplie le tout).
* Le système refuse de l'activer si le signal est instable ou hors plage (joystick non relié : des broches flottantes feraient dériver le pointeur).
* Les broches 1, 2, 8 et 9 sont alors « in use » (Pins) ; on peut continuer à utiliser une souris USB en même temps.
* Réglages enregistrés dans `/disk/System/settings.ini` (`joy`, `joy_speed`, `joy_invx`, `joy_invy`). Constantes : `main/joystick.h`.

## 3. Clés USB (stockage de masse)

* Brancher une **clé USB en FAT32** sur le port USB du système (celui du clavier et de la souris ; un **hub** convient). Elle est montée en
  lecture/écriture sous **/usb**. Une seule clé à la fois.
* **Files > Go > USB drive** l'ouvre ; copier/coller fonctionne entre le disque interne, la clé et la carte SD (Files > Go > Internal drive / SD card).
  Les fichiers `.png`, `.bmp`, `.txt`… s'ouvrent depuis la clé comme depuis le disque.
* **Avant de débrancher : Files > Go > Eject USB drive** (ou Settings > Hardware… > Eject) pour que les écritures soient terminées.
* Les applications `.elf` y accèdent par `/usb/...` (`file_read`, `file_write`, `fopen`, `sd_list`) et testent la présence avec `usb_status()` (API version 4).
* Alimentation : le port doit fournir le 5 V (VBUS). Avec une carte dont le port USB natif n'alimente pas, utiliser un hub alimenté. Une clé qui
  consomme beaucoup (disque dur sans alimentation) ne conviendra pas.
* Pas de NTFS ni exFAT (FAT32 seulement). Une clé non lisible est signalée dans Settings > Hardware… (« attached but not readable »).
* Le chien de garde du port USB (qui coupe puis rétablit l'alimentation tant qu'aucun clavier ni souris n'est reconnu) tient compte de la clé : elle n'est plus
  « réinitialisée » en boucle quand elle est seule.

## 4. Limites actuelles
* Écran tactile non géré (le contrôleur XPT2046 de la carte n'est pas lu).
* Non testé sur le matériel réel : brochage, orientation de l'écran (`LCD_MADCTL`), inversion des couleurs et sens des axes du joystick sont les
  quatre réglages à ajuster au premier essai.
* Une seule clé USB à la fois ; pas de hot-plug de deux clés.
