# Lire des vidéos sur Bevel OS

Bevel OS lit des vidéos **préparées** au format `.bvv` (« Bevel video »). Une vidéo MP4 est préparée **une fois sur un PC**
(`tools/bvv_convert.py`), puis le fichier `.bvv` se copie sur une clé USB (FAT32) et se lit sur la carte.
**Il n'y a pas de son** : la carte n'a pas de sortie audio.

## 1. Utilisation en bref

1. **Sur le PC** (Python 3, `pip install numpy`, et ffmpeg : `winget install Gyan.FFmpeg`, ou `ffmpeg.exe` dans `tools\ffmpeg\`) :
   - glisser une vidéo, un dossier ou **la clé USB** sur `tools\prepare_videos.bat`, ou
   - `python tools\bvv_convert.py E:\` (E: = la clé). Chaque `film.mp4` donne un `film.bvv` à côté ; ce qui est déjà préparé est
     sauté (relancer est sans danger).
2. **Brancher la clé sur la carte.** Si elle contient des vidéos, une boîte propose d'ouvrir la **Bibliothèque vidéo**
   (option désactivable dans la bibliothèque ; réglage `video_autoplay` de `settings.ini`).
3. **Double-cliquer** une vidéo dans la bibliothèque, ou un fichier `.bvv` dans *Files*. Ouvrir un `.mp4` dans *Files* joue le
   `.bvv` voisin s'il existe ; sinon une boîte explique comment le préparer. Le programme **Video Player** est aussi sur le
   bureau.

Dossiers regardés par la bibliothèque : racine et `Videos`, `Video`, `Movies` de la clé (`/usb`), racine et `Videos` de la
carte SD (`/sd`), `/disk` et `/disk/Videos`.

## 2. Pourquoi la préparation se fait sur le PC

Le MP4 est un conteneur : la vidéo est en général du **H.264** (puis du son AAC). L'ESP32-S3 (2 cœurs à 240 MHz, pas de décodeur
vidéo) ne peut pas décoder du H.264 à 24 images par seconde, et les décodeurs logiciels existants ne gèrent qu'un sous-ensemble
(profil *baseline*, sans images B), alors que la plupart des fichiers sont en profil *high*. Une « préparation » sur la carte
serait donc soit impossible, soit des dizaines de fois plus longue que la vidéo, et seulement pour certains fichiers.
Le PC fait ce travail en quelques secondes à quelques minutes et produit un fichier que la carte lit sans calcul.

Ce que fait la préparation (`bvv_convert.py`) :

- redimensionne dans une boîte de **320×240** par défaut (proportions gardées ; `--size 240x160` convient à l'écran SPI) ;
- ramène à **24 images/s** (`--fps`) ;
- réduit les couleurs au format de l'écran, **RGB222 (64 couleurs)**, avec un tramage ordonné **fixe** : une zone immobile donne
  exactement les mêmes octets d'une image à l'autre, donc rien à stocker ;
- ignore les variations de couleur plus petites que `--gate` (8 sur 255) : supprime le bruit de la vidéo, réduit beaucoup le fichier ;
- code des images clés (toutes les `--key-seconds`, 2 s, pour pouvoir se déplacer dans la vidéo) et des images « différence »
  compressées par plages.

Un seul fichier plutôt qu'un dossier de milliers d'images : sur une clé FAT32, l'ouverture de chaque fichier coûte cher ; un fichier
se lit d'une traite. Le convertisseur affiche le débit obtenu et prévient au-dessus de 600 Ko/s (voir §5).

## 3. Commandes du lecteur

| Action | Souris | Clavier |
|---|---|---|
| Lecture / pause | clic sur l'image, bouton | Espace |
| Aller à un endroit | curseur du bas | ← → : ±5 s ; ↑ ↓ : ±30 s ; Début : au début |
| Plein écran (fenêtre maximisée) | double-clic | F |
| Taille d'origine / ajustée | | Z |
| Boucle | | L |
| Fermer | | Échap |

L'image est centrée et agrandie à la taille de la fenêtre (multiple entier quand il convient, sinon au plus proche voisin).

## 4. Le tampon de lecture (le « ReadyBoost » de Bevel OS)

Lire une clé USB image par image serait trop lent et irrégulier. Pendant la lecture, une tâche (cœur système) lit le fichier
**en avance**, par blocs de 32 Ko, dans un anneau de **1 Mo en PSRAM** (`VIDEO_RING_KB` dans `video.c`, environ 3 s de vidéo à
350 Ko/s). Le lecteur (tâche graphique) prend les images dans l'anneau, les décode dans l'image affichée et la peint.
Si la clé ne suit pas, l'horloge de lecture **s'arrête** (« buffering… » dans le titre) au lieu de sauter des images, car une
image « différence » a besoin de la précédente. Débrancher la clé pendant la lecture ferme le lecteur avec un message.

## 5. Débit et réglages

Le débit de lecture d'une clé sur l'USB pleine vitesse de l'ESP32-S3 est de l'ordre de 0,5 à 1 Mo/s (à mesurer sur votre clé).
Si le convertisseur annonce plus de 600 Ko/s ou si la lecture s'arrête souvent : `--gate 16` (plus de bruit ignoré), une
`--size` plus petite (240x180), moins d'images (`--fps 20`), ou `--no-dither` pour les dessins animés.
`--gamma 1.2` assombrit les tons moyens (si l'écran paraît délavé), `--gamma 0.8` les éclaircit.

## 6. Format `.bvv` (version 1, petit-boutiste)

```
0   "BVV1"
4   u16 largeur         6   u16 hauteur
8   u16 fps_num         10  u16 fps_den        (24/1)
12  u32 nombre d'images 16  u32 décalage de l'index
20  u32 taille de la plus grande image         24  u32 distance entre images clés (info)
28  u32 réservé (0)
32  images, les unes après les autres
…   index : nombre d'images + 1 entrées u32 = décalage de chaque image, bit 31 = image clé ; la dernière entrée = début de l'index
```

Un pixel = un octet `(B << 4) | (G << 2) | R` (le format de l'écran, rien à convertir). Une image est une suite de jetons
`op << 6 | n`, avec `n < 63` → nombre = `n + 1`, `n = 63` → nombre = `64 + u16` qui suit :

| op | sens |
|---|---|
| 0 | LITTÉRAL : `nombre` octets suivent |
| 1 | SAUT : `nombre` pixels inchangés par rapport à l'image précédente (interdit dans une image clé) |
| 2 | RÉPÉTITION : un octet suit, répété `nombre` fois |

La somme des nombres doit être exactement `largeur × hauteur`. Le décodeur (`main/bvv.c`, 60 lignes, sans dépendance au système)
vérifie tout et refuse un fichier abîmé au lieu de planter. Fichier limité à 2 Go (bit 31 des décalages).

## 7. Tests

`python tools/tests/bvv/test_bvv.py` (Python, numpy, gcc, ffmpeg) : encodage → fichier → décodeur C compilé avec ASan/UBSan, image
par image identique à ce que le convertisseur a calculé ; fichiers tronqués ou aux octets abîmés refusés sans plantage.
Ces tests couvrent le **format et les convertisseurs**. Le lecteur (`video.c`) a été compilé en vérification de syntaxe mais
**pas encore essayé sur la carte** : les temps de lecture réels (débit USB, image/s) sont à mesurer.

## 8. Limites connues et idées

- Pas de son (pas de sortie audio sur la carte).
- FAT16/FAT32 uniquement (comme le reste du support USB) ; un seul disque USB à la fois.
- Plusieurs fenêtres vidéo peuvent être ouvertes, chacune avec son tampon de 1 Mo.
- Pour décoder sur la carte il faudrait un format plus simple que le H.264, par exemple du **MJPEG** (le ROM de l'ESP32-S3
  contient un décodeur JPEG) ; la préparation sur la carte serait alors possible, au prix de fichiers beaucoup plus gros.
