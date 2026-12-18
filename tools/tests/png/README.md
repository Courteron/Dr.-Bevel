# Test du décodeur PNG sur PC

Le décodeur (`main/png.c`) se compile aussi sur un PC grâce à `miniz_shim.h`, qui remplace l'inflate de la ROM de
l'ESP32 par zlib. Cela permet de le tester avec de vraies images, sans la carte.

```sh
# 1. fabriquer des PNG de test (Pillow : pip install pillow)
python3 make_pngs.py
# 2. compiler (zlib de développement installée : libz-dev)
gcc -O1 -g -fsanitize=address,undefined -DPNG_HOST -I. -I../../../main test_png.c ../../../main/png.c ../../../main/jpeg.c -lz -o test_png
# 3. décoder : test_png fichier.png largeur_max hauteur_max sortie.ppm
./test_png rgb8.png 580 600 rgb8.ppm
```
Le programme affiche la taille d'origine et la taille réduite, et écrit une image PPM (les 64 couleurs de l'écran)
que vous pouvez ouvrir dans un visionneur ou comparer à Pillow.
