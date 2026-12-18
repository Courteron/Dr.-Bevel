# Écrire une application pour Bevel OS : broches, carte SD, internet

Ce document décrit les **API versions 2, 3 et 4** des applications chargeables (`.elf`) : accès aux **broches (GPIO, PWM, ADC)**,
à une **carte SD externe**, à **internet** (HTTP/HTTPS et sockets TCP) (version 2), puis à **I2C, port série (UART) et SPI**
(version 3) et à une **clé USB** (version 4). Tout est dans `apps/bevel.h`.
Les programmes de la version 1 (Snake, Hello, Doom…) continuent de fonctionner : les nouvelles fonctions sont
ajoutées **à la fin** de la table.

> **Audio** : la carte n'a pas de sortie son, il n'existe donc pas (encore) d'API audio. Voir la fin du document.

## 1. Squelette d'une application

```c
#include <stdio.h>
#include <string.h>
#include "bevel.h"

int app_main(const bevel_api_t *os, const char *arg)
{
    if (os->version < 2) return 1;                 // firmware trop ancien : pas de broches / SD / réseau
    if (os->win_open("Mon app", 300, 160) != 0) return 1;
    for (;;) {
        bv_event_t e;
        while (os->event(&e, 30)) {                // attend jusqu'à 30 ms, sert aussi de cadence
            if (e.type == BV_CLOSE) return 0;
            if (e.type == BV_KEY_DOWN && e.key == BV_K_ESC) return 0;
        }
        os->clear(BV_RGB(0, 0, 1));
        os->text(8, 8, "Bonjour", BV_FONT_UI, BV_RGB(3, 3, 3));
        os->flush();
    }
}
```

Les autres fonctions (dessin, fichiers, mémoire, messages) sont décrites dans les commentaires de `apps/bevel.h` ;
`apps/Hello.c` et `apps/Snake.c` sont de bons points de départ. Les appels de l'API v2 se font depuis la tâche de
l'application ; ils sont bloquants (sauf les lectures de broches, instantanées) : une application qui télécharge
n'affiche rien pendant ce temps, comme dans le navigateur.

## 2. Compiler et installer une application

### Sous Windows
1. Installer ESP-IDF 5.5 (le compilateur `xtensa-esp32s3-elf-gcc` en fait partie) et ouvrir **« ESP-IDF 5.5 PowerShell »**.
2. Dans le dossier du projet : `.\tools\build_apps.ps1 MonApp` → produit `disk\Apps\MonApp.elf`
   (sans argument, toutes les applis de `apps\` sont compilées).
3. Copier le `.elf` sur le lecteur interne de Bevel OS, au choix :
   - **par le port série** : `pip install pyserial`, puis dans deux terminaux
     `set BV_PORT=COM5` ; `python tools\bv.py daemon` (laisser tourner) ;
     `python tools\bv.py put disk\Apps\MonApp.elf /disk/Apps/MonApp.elf`
   - **ou en l'intégrant au firmware** (voir §7) : l'appli est alors restaurée à chaque flash.
4. L'application apparaît parmi les programmes du lecteur (dossier `Apps`), où elle se lance comme les autres.

### Sous Linux / macOS
`bash tools/build_apps.sh` (utilise `export.sh` d'ESP-IDF si le compilateur n'est pas dans le PATH).

## 3. Broches (GPIO)

### Broches utilisables
| GPIO | Remarque |
|---|---|
| 1, 2, 8, 9 | analogiques (ADC1) |
| 10, 11, 12, 13 | **réservées à la carte SD** : libres seulement tant que la carte n'est pas montée (CS 10, MOSI 11, SCK 12, MISO 13) |
| 14, 21 | usage général |
| 38 | usage général |
| 39, 40, 41, 42 | usage général (ce sont aussi les broches JTAG) |
| 47, 48 | usage général, **logique 1,8 V** sur les cartes à PSRAM octale (N16R8) : ne pas y brancher du 3,3 V |

**Interdites** (utilisées par le système, `gpio_usable()` renvoie 0) : 0 (BOOT), 4-7 et 15-18 (VGA), 19-20 (USB),
26-32 (flash), 33-37 (PSRAM), 43-44 (console), 3, 45 et 46 (straps de démarrage).
Les entrées/sorties sont en **3,3 V, 40 mA maximum par broche** : utiliser une résistance pour une LED, un transistor
ou un relais pour une charge.

### Fonctions
| Fonction | Rôle |
|---|---|
| `int gpio_usable(int pin)` | 1 si la broche est libre pour les applis en ce moment |
| `int gpio_mode(int pin, int mode)` | `BV_PIN_IN`, `BV_PIN_IN_PULLUP`, `BV_PIN_IN_PULLDOWN`, `BV_PIN_OUT`, `BV_PIN_PWM`, `BV_PIN_ADC`. Renvoie 0 ou une erreur |
| `int gpio_write(int pin, int level)` | écrit 0/1 ; la broche doit être en `BV_PIN_OUT` |
| `int gpio_read(int pin)` | lit 0/1 (entrées **et** sorties) ; négatif si erreur ou broche non configurée |
| `int gpio_pwm(int pin, int freq_hz, int duty_permille)` | PWM 1–40000 Hz, rapport cyclique 0–1000 (‰) ; configure la broche tout seul. 8 broches PWM au plus ; **les voies 0-1, 2-3, 4-5, 6-7 partagent leur fréquence** (la dernière demandée gagne) |
| `int gpio_analog(int pin)` | 0–4095 (≈ 0–3,1 V) ; broche en `BV_PIN_ADC`, uniquement GPIO 1, 2, 8, 9 (10 si la SD est démontée). Non linéaire près des extrémités |

Codes d'erreur : `-1` broche interdite/occupée, `-2` mauvais mode ou paramètre, `-3` pas de voie PWM libre / pas d'ADC sur cette broche, `-4` erreur matérielle.
Les broches **restent configurées après la fermeture de l'application** : remettez-les en entrée à la fin
(`gpio_mode(pin, BV_PIN_IN)`), comme le fait `apps/GpioDemo.c`.

### Exemple : bouton + LED
```c
int led = 14, bouton = 21;
if (os->gpio_usable(led) && os->gpio_usable(bouton)) {
    os->gpio_mode(led, BV_PIN_OUT);
    os->gpio_mode(bouton, BV_PIN_IN_PULLUP);        // bouton entre la broche et GND
    for (;;) {
        os->gpio_write(led, os->gpio_read(bouton) == 0);   // allumée tant que le bouton est appuyé
        os->sleep_ms(10);
    }
}
```

## 4. Carte SD externe

### Câblage (mode SPI)
| Module SD | ESP32-S3 |
|---|---|
| CS | GPIO 10 |
| MOSI (DI) | GPIO 11 |
| SCK (CLK) | GPIO 12 |
| MISO (DO) | GPIO 13 |
| VCC | 3,3 V (ou 5 V si le module a un régulateur) |
| GND | GND |

Carte formatée en **FAT32**. Fils courts. Les numéros se changent dans `main/hw.h` (`HW_SD_*`) puis on recompile.

### Fonctions
| Fonction | Rôle |
|---|---|
| `int sd_mount(void)` | monte la carte sous **/sd** ; 0 = ok, `-3` pas de carte, `-4` carte non FAT, `-2` erreur de bus |
| `void sd_unmount(void)` | démonte (à faire avant de retirer la carte) |
| `int sd_status(int *mb_total, int *mb_free)` | 1 si montée (tailles en Mo), sinon 0 |
| `int sd_list(const char *dir, char *out, int max)` | noms séparés par `\n`, les dossiers finissent par `/` ; renvoie le nombre d'entrées ou <0 |

Une fois montée, tous les accès fichiers passent par le préfixe `/sd/` :

```c
os->sd_mount();
os->file_write("/sd/log.txt", "bonjour\n", 8);      // file_read / file_write de l'API
FILE *f = fopen("/sd/data/mesures.csv", "ab");       // ou le fopen/fread/fwrite habituel
```

`file_read` et `file_write` travaillent sur des fichiers entiers (ils sont plafonnés par la taille du tampon
que vous fournissez) ; pour de gros fichiers, utilisez `fopen`/`fread`/`fwrite`/`fseek` (8 fichiers ouverts au plus par
application, fermés automatiquement quand elle se termine). Les noms sont en 8.3 ou en noms longs FAT selon la
configuration ; évitez les accents. Le programme **Pins** (menu Bevel) monte et démonte aussi la carte.

## 5. Internet

L'utilisateur se connecte au Wi-Fi dans le programme **Network** ; l'application n'a qu'à s'en servir.

| Fonction | Rôle |
|---|---|
| `int net_status(char *ssid, int ssid_n, char *ip, int ip_n)` | `BV_NET_OFF`, `BV_NET_CONNECTING` ou `BV_NET_CONNECTED` ; `ssid` et `ip` peuvent être `NULL` |
| `int net_get(const char *url, void *buf, int max, int *http_status)` | GET **http:// ou https://** (redirections suivies, certificats vérifiés). Place la réponse dans `buf` (terminée par `\0`, tronquée à `max-1` octets), renvoie le nombre d'octets, ou `<0` : `-1` pas de réseau, `-2` échec, `-5` mémoire. `http_status` reçoit 200, 404… |
| `int sock_open(const char *host, int port, int timeout_ms)` | connexion TCP ; renvoie un identifiant ≥ 1 ou `<0` (`-1` pas de réseau, `-2` échec, `-3` 4 sockets déjà ouverts) |
| `int sock_send(int sock, const void *buf, int len)` | envoie tout, renvoie `len` ou `<0` |
| `int sock_recv(int sock, void *buf, int max, int timeout_ms)` | octets lus ; `0` = rien reçu dans le délai ; `<0` = fermé par le serveur ou erreur |
| `void sock_close(int sock)` | ferme (les sockets restants sont fermés quand l'application se termine) |

```c
char page[2000];
int http = 0;
int n = os->net_get("https://example.com/", page, sizeof(page), &http);
if (n >= 0 && http == 200) os->text(8, 8, page, BV_FONT_MONO, BV_RGB(3, 3, 3));
```

Limites : `net_get` fait **un GET à la fois pour tout le système** (le navigateur et les applis passent chacun leur
tour) ; ni POST ni en-têtes personnalisés — pour cela, ouvrez un socket et écrivez la requête HTTP à la main
(`apps/NetDemo.c`, touche S). Les sockets sont en **TCP clair** (pas de TLS) : pour du HTTPS, utilisez `net_get`.
Le délai d'une connexion `net_get` est d'environ 12 s. Gardez les tampons petits (quelques Ko) ; allouez les gros avec
`os->alloc()` (PSRAM, libérée à la fin de l'application).

## 5b. I2C, port série (UART) et SPI (API version 3)

Testez `os->version >= 3`. Les broches se choisissent à l'ouverture : elles doivent être libres (`gpio_usable()`), et
**tant que le bus est ouvert elles ne sont plus utilisables comme GPIO**. Tout ce qu'une application ouvre est
**fermé automatiquement** quand elle se termine (même en cas de plantage). Codes d'erreur d'ouverture :
`-1` broche non utilisable, `-2` valeur invalide, `-3` déjà ouvert, `-4` erreur du pilote.

### I2C (maître, un seul bus)
| Fonction | Rôle |
|---|---|
| `int i2c_open(int sda, int scl, int khz)` | 10 à 1000 kHz. Les pull-up internes sont activés, mais mettez des **4,7 kΩ vers 3,3 V** sur SDA et SCL |
| `void i2c_close(void)` | libère les deux broches |
| `int i2c_scan(uint8_t *found, int max)` | adresses 7 bits 0x08–0x77 qui répondent ; renvoie leur nombre |
| `int i2c_write(int addr, const void *data, int len)` | 0 = ok, `<0` = pas d'acquittement / erreur |
| `int i2c_read(int addr, void *data, int len)` | idem |
| `int i2c_write_read(int addr, const void *w, int wlen, void *r, int rlen)` | écriture, redémarrage, lecture (lire un registre) |

```c
os->i2c_open(14, 21, 400);
uint8_t reg = 0x75, id;                                  // exemple : registre WHO_AM_I d'un capteur à 0x68
if (os->i2c_write_read(0x68, &reg, 1, &id, 1) == 0) { /* id contient la valeur */ }
```

### Port série (UART 1 et 2, 8N1)
| Fonction | Rôle |
|---|---|
| `int uart_open(int port, int tx, int rx, int baud)` | port 1 ou 2 ; 300 à 2 000 000 bauds ; `tx` ou `rx` peut valoir -1 |
| `void uart_close(int port)` | |
| `int uart_write(int port, const void *buf, int len)` | octets écrits |
| `int uart_read(int port, void *buf, int max, int timeout_ms)` | octets lus (0 = rien dans le délai) ; tampon de réception de 2 Ko |

L'UART 0 est la console du système (port COM), il n'est pas accessible. Croiser les fils (TX ↔ RX) et relier les masses ;
le niveau est du **3,3 V** (utiliser un adaptateur pour du RS-232 ou du 5 V).

### SPI (maître, sur son propre périphérique SPI3)
| Fonction | Rôle |
|---|---|
| `int spi_open(int sck, int mosi, int miso, int cs, int khz, int mode)` | 1 à 40000 kHz, mode 0 à 3 ; `cs = -1` : vous pilotez la sélection vous-même (avec `gpio_write`) |
| `void spi_close(void)` | |
| `int spi_transfer(const void *tx, void *rx, int len)` | 1 à 256 octets ; `tx` ou `rx` peut être `NULL` ; 0 = ok. La sélection `cs` est gérée par le système pendant le transfert |

`mosi` ou `miso` peut valoir -1 (pas les deux) ;
la carte SD utilise un autre périphérique (SPI2), les deux peuvent donc coexister.

## 5c. Clé USB (API version 4)

Une clé USB FAT32 branchée sur le port USB (hub accepté) est montée en **/usb**. Elle peut apparaître et disparaître à tout moment : testez-la.

| Fonction | Rôle |
|---|---|
| `int usb_status(int *mb_total, int *mb_free)` | 1 si une clé est montée (tailles en Mo), sinon 0 |
| `file_read` / `file_write` / `fopen` | fonctionnent avec les chemins `/usb/...`, comme avec `/sd/...` |
| `sd_list("/usb/dossier", out, max)` | liste un dossier de la clé (même format que pour la carte SD) |

```c
if (os->version >= 4 && os->usb_status(NULL, NULL)) os->file_write("/usb/note.txt", "bonjour\n", 8);
```
Fermez vos fichiers avant que l'utilisateur éjecte la clé (Files > Go > Eject USB drive).

## 6. Les programmes fournis

* **Pins** (bureau et menu Bevel) : liste des broches libres avec fonction, valeur (HIGH/low, tension ADC, fréquence PWM),
  boutons *Mode >* (entrée / pull-up / pull-down / sortie / PWM / ADC), *Toggle*, *PWM…* (fréquence et rapport cyclique,
  par exemple `1000,50`) et *SD card on/off*. Les valeurs se rafraîchissent plusieurs fois par seconde.
* Dans **Pins**, les boutons **I2C…**, **Serial…** et **SPI…** ouvrent des outils interactifs : scan et lecture/écriture I2C
  (valeurs en hexadécimal), terminal série (port 1 ou 2, bauds au choix, CR+LF facultatif), transfert SPI. Leur code
  est dans `main/app_pins_bus.c` (voir `docs/PINS-APP.md`).
* **Picture Viewer / Web Picture Viewer** : affichent les images **PNG et JPEG** (fichier ou adresse http/https), réduites
  automatiquement ; le **navigateur** affiche aussi les PNG et JPEG, et des miniatures dans les pages (voir `docs/DEVELOPER-GUIDE.md`, §10).
* **I2cDemo** : scan de l'I2C sur GPIO 14/21, touche R pour recommencer.
* **GpioDemo** : LED qui clignote (GPIO 14), entrée avec pull-up (21), PWM qui monte et descend (38).
* **NetDemo** : touche R = `net_get`, touche S = socket TCP brut vers example.com.
* **SdDemo** : touche M = monter/démonter, L = lister la racine, W = écrire et relire `/sd/bevel.txt`.

Les sources sont dans `apps/`, les programmes compilés dans `disk/Apps/` et restaurés à chaque flash du firmware.

## 7. Intégrer une application au firmware, ou étendre l'API

* **Appli fournie avec le système** : mettre `apps/MonApp.c`, la compiler (§2), puis dans `main/CMakeLists.txt` ajouter
  `"../disk/Apps/MonApp.elf"` à `EMBED_FILES`, et dans `main/storage.c` la ligne `BUNDLED(MonApp, "MonApp.elf");`.
* **Appli intégrée (code C complet, tout le matériel)** : voir `main/app_pins.c` (fenêtre avec les widgets du système) ;
  déclarer `app_xxx()` dans `main/apps.h`, ajouter une ligne dans `main/apps.c` et le fichier dans `main/CMakeLists.txt`.
  Une erreur dans une appli intégrée plante tout le système, contrairement à une appli `.elf`.
* **Ajouter une fonction à l'API** : (1) le prototype **à la fin** de `bevel_api_t` dans `apps/bevel.h`, (2) la fonction
  `api_xxx()` dans `main/app_loader.c` (macros `ENTER_R(...)`/`LEAVE` pour que le système sache que l'appli est dans un
  appel bloquant), (3) son adresse **à la fin** de la table `s_api`, (4) incrémenter `BEVEL_API_VERSION`.
  Ne jamais insérer au milieu : les anciennes applications cesseraient de fonctionner.
* Le code matériel est dans `main/hw.c` / `main/hw.h` ; la liste des broches autorisées est le tableau `s_pins`.

## 8. Audio : ce qu'il faudrait

La carte n'a pas de DAC ni d'amplificateur. Pour ajouter du son :
1. Brancher un ampli I2S (MAX98357A) + haut-parleur sur trois broches libres, par exemple GPIO 39 (BCLK), 40 (LRC), 41 (DIN),
   ou une sortie PWM filtrée (résistance + condensateur) pour un son rudimentaire.
2. Ajouter dans `main/hw.c` un petit pilote (`driver/i2s_std.h`) et dans l'API une fonction du genre
   `audio_play(const int16_t *pcm, int samples, int rate)` en suivant le §7.
   Retirer ces broches du tableau `s_pins` pour qu'elles ne soient plus proposées comme GPIO.

## 9. Bon à savoir
* Les fonctions v2 sont sûres vis-à-vis des plantages d'application : sockets et fichiers sont fermés par le système.
* Pas d'interruptions ni d'I2C/SPI/UART génériques dans cette version : uniquement GPIO, PWM, ADC et la SD.
* Testez toujours `os->version >= 2` ; un message clair vaut mieux qu'un plantage sur un vieux firmware.
