# Medidas base (Fase 0)

Punto de partida del constructor `.nds`: cuánto tarda cada frame **antes** de cambiar de dónde se
leen los archivos. La Fase 1 tiene que quedar dentro de un 5 % de estas cifras.

## La copia del juego

| Dato | Valor |
| --- | --- |
| Archivo | `data.win` de Undertale para PC (cabecera GEN8: `UNDERTALE`) |
| Tamaño | 62.921.978 bytes |
| SHA-256 | `b718f8223a5bb31979ffeed10be6140c857b882fc0d0462b89d6287ae38c81c7` |

El hash no es un dato del juego: sirve para que el constructor reconozca esta versión.

## Runner medido

`main` con la v38 (commit `e98f21c` y la documentación encima), compilado con BlocksDS. No incluye
ningún cambio de NitroFS.

## En el simulador

Milisegundos por frame a 134 MHz. Undertale va a 30 fps, así que la meta es **33 ms o menos**.
Cada sala se jugó 1500 frames apretando Z, X y las flechas (`tools/sim/inputs/mash.txt`); se
cuentan los frames 100 a 1500. Con esa entrada el personaje se mueve y a veces pasa a la sala
siguiente, que también entra en la media.

| Sala | Qué es | Media | p90 | Peor frame | Frames de más de 33 ms |
| --- | --- | ---: | ---: | ---: | ---: |
| `room_ruins1` | Inicio de las Ruinas | 21,2 | 23,7 | 106,2 | 3 % |
| Encuentro con Flowey (balas) | Una batalla (`navatk.txt`, frames 5303 a 5455) | 32,4 | — | 57,3 | — |
| Entrada a la batalla del Dummy | El cambio a la batalla (4 frames) | 166,4 | — | 424,2 | — |
| `room_tundra_spaghetti` | Puzle de nieve de Snowdin | 214,3 | 226,5 | 663,5 | 94 % |
| `room_water_waterfall` | Primer plano de Waterfall (cascadas) | 71,6 | 93,2 | 175,1 | 93 % |
| `room_water_prewaterfall` | Sala de la lluvia antes de la cascada | 82,2 | 108,5 | 151,4 | 86 % |
| `room_fire6` | Lava de Hotland | 64,5 | 65,2 | 88,1 | 100 % |

Las batallas salen de la partida de referencia desde el inicio del juego
(`tools/sim/inputs/navatk.txt` con `tools/sim/scripts/pfdir.sh`), porque a una batalla no se puede
entrar directo.

El simulador estima; para comparar dos versiones sirve, pero la cifra que cuenta es la de la DSi.

## En tu DSi

El runner escribe en la pantalla de abajo, cada 300 frames (unos 10 segundos), una línea así:

```text
F600: 25.0fps t=38.2 p=1.5 d=212 u=0 x=0 r=3 h=40 m=1830K snd dlg
```

* `t`: milisegundos que tarda el juego en calcular cada frame (la media de esos 300 frames).
* `p`: milisegundos que tarda en mandar la imagen a la pantalla.
* El frame completo es `t + p`. Con la meta de 30 fps, `t + p` tendría que quedar en 33 o menos.

Para cada sala de la tabla: entra, quédate ahí al menos 20 segundos y anota la segunda línea `F…`
que salga estando dentro (la primera puede mezclar la sala anterior). Si los diálogos tapan la
pantalla de abajo, espera a que se cierren.

| Sala | t (v38, SD) | p (v38, SD) | t (Fase 1, NitroFS) | p (Fase 1, NitroFS) |
| --- | ---: | ---: | ---: | ---: |
| Inicio de las Ruinas | | | | |
| Batalla (Flowey o el Dummy) | | | | |
| Puzle de nieve de Snowdin | | | | |
| Primer plano de Waterfall | | | | |
| Lava de Hotland (`room_fire6`) | | | | |
