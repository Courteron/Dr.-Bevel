# .bevelcss — styles par site pour le navigateur Bevel

Fichier texte `/disk/Styles/<domaine>.bevelcss` (s'applique au domaine et à ses sous-domaines).
Pas de CSS ni de JS : analysé une fois par page, résolu en ~1,5 Ko, appliqué pendant la mise en page.

    bevelcss 1
    @ /wiki/*                 portée : chemin (* = tout) ; défaut /*
    page bg=333 fg=000        fond + texte par défaut (couleur = 3 chiffres R G B de 0 à 3, ou nom)
    h2 fg=002 bg=332 line-after gap=8
    sup.reference hide        masquer : tag, tag.classe, tag#id, .classe, #id

Propriétés : `bg= fg= bold big hide line-before line-after gap=N` (les drapeaux acceptent `=0`).
Sélecteurs de style : page h1 h2 h3 p a li b code pre quote td th table.
Édition : menu Style (Ctrl+E) → clic sur un élément → couleurs, gras, lignes, masquer le bloc → Save style.
Préréglage fourni : wikipedia.org (écrasé par un fichier utilisateur du même nom).
