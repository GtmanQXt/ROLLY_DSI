# Memory on the DSi (v39, v40)

## Leak check (December 2026)

- **Host, AddressSanitizer + LeakSanitizer:** 6 Undertale areas, 20,000 frames each (ruins, Snowdin
  spaghetti, Waterfall, Hotland fire6, Core, battle). No leaked allocation and no invalid access.
- **DSi simulator (`tools/sim`):** 8 areas, 12,000 frames each. Free heap stays flat in every room
  (it moves only while caches fill and empty). A 17,000-frame playthrough goes up and down with the
  rooms, with no steady fall.

So the engine does not leak. What can still end a game is a **peak**: a room that needs more RAM
at once than is free (Snowdin's spaghetti room leaves ~1 MB).

## Where the RAM goes at start-up (simulator, Undertale)

| Stage | Takes |
|---|---|
| package metadata (63,977 strings, 2.3 MB of text, kept in RAM) | ~3.5 MB |
| bytecode | ~2.8 MB |
| graphics metadata | ~2.8 MB |
| audio metadata + code names | ~1.5 MB |
| world (rooms, objects) | ~0.7 MB |

About 2.9 MB are free when the first room starts. Textures and sounds already stay on the SD card
(`regml-dsi.texpack`, `regml-dsi.sndpack`) and are read when needed; a RAM cache of textures only
uses memory the game does not need (it keeps 2.5 MB free).

## What v39 adds

- **Emergency reserve** (`src/platform/dsi/memguard.cpp`): 384 KB set aside at start. When an
  allocation does not fit, the reserve is freed so it succeeds. At the start of the next frame the
  game drops every cache that only saves SD reads (decoded scripts, picture caches, collision
  routes) and takes the reserve again once 512 KB more are free.
- **Collision route cache** limited to 4,096 entries on the DSi (it could grow to ~2 MB).

Simulator test with RAM taken away on purpose (spaghetti room): v38 stopped with "out of memory"
with 700 KB less; v39 keeps playing with 3 cache flushes in 3,000 frames. Frame times are the same
as v38.

## What v40 adds: the game's text stays on the SD card

Undertale's `textdata_en` and `textdata_ja` scripts put every line of the game into two ds_maps
(16,455 `ds_map_add(map, key, text)` calls each, 724 KB of bytecode apiece). Those maps cost
~1.3 MB, and since every text was referenced, all 2.3 MB of STRG text had to stay in RAM.

- **Text read on demand** (`src/package.cpp`, DSi builds): STRG text is no longer loaded at
  start. A string is read from data.win the first time it is used, with the ~4 KB of strings
  around it, into 32 KB slabs (few large blocks rather than many small ones, so the heap does not
  fragment). Text once read stays, because the VM hands out views into it.
- **Native `textdata_en` / `textdata_ja`** (`src/game.cpp`, used only when the script's bytecode
  hash matches): the ds_map is created as before, but holds a sorted table of 12 bytes a pair
  (key hash, key and text string IDs). `ds_map_find_value` / `ds_map_exists` look keys up there
  and read the text when it is first needed. Any other operation on the map (add, delete,
  iterate, size changes, json) first turns the table into ordinary entries, so behaviour cannot
  change. On host builds, `REGML_CHECK_TEXT_TABLE=1` runs the real script too and compares every
  key: 16,455 keys per language, 0 differences.

Results (simulator, Undertale):

| | v39 | v40 |
|---|---|---|
| Free when the first room starts | 3020 KB | 4689 KB |
| Free at frame 300 of a playthrough | 1685 KB | 4280 KB |
| Free during a 17,000-frame playthrough | 1.2-1.9 MB | 2.6-3.4 MB |
| Text held in RAM | 2.3 MB | ~0.65 MB |
| Snowdin spaghetti room survives RAM taken away | ~1 MB | 2.9 MB (all tried) |

Host checks: identical frame hashes in 7 rooms and in a 9,000-frame playthrough compared frame by
frame; 8/8 tests and the 6 reference hashes. Average frame time unchanged (17.1 ms over 17,000
frames). With more RAM free, a monster's death dust is drawn in full again (up to the 150-column
cap), so those battle frames cost more than in v39, where the dust was mostly skipped for lack of
RAM. The texture RAM cache now also has room to work, which saves SD reads on hardware.

# Dialogue only on the lower screen (v41)

With `regml-dsi.fontpack` present, dialogue now shows only on the lower screen: on the upper one
the text writer's letters, the dialogue box (`obj_dialoguer`'s Draw event still runs, without its
`draw_rectangle` calls) and the talking portraits (fontpack portraits, and `obj_face*` instances
while a dialogue is shown, which covers Flowey's portrait, drawn with his map sprite) are not drawn.
Menus and the battle interface stay on the upper screen. To get the old behaviour (dialogue on both
screens), put an empty file named `dialogos-arriba.txt` next to data.win.

## v42: escena de Sans en Snowdin

El disparador del diálogo del "favor" (obj_sansbyetrigger) es un objeto sólido sin
guarda en su evento de colisión. En GameMaker, si uno de los dos objetos es sólido,
ambos vuelven a su posición anterior antes del evento, así que el evento corre una vez.
El motor no lo hacía: el evento se repetía cada cuadro, creaba un diálogo nuevo y
recargaba la música cada vez (texto encimado, música cortada, juego muy lento).
Ahora el pase de colisiones aplica esa regla. Ocho salas de prueba dan el mismo hash.

## v43: retratos completos abajo

El retrato de Toriel son varios objetos obj_face* (cuerpo + ojos/boca). La v41 ocultaba
el dibujo por defecto de esos objetos antes de copiarlo abajo, y solo llegaban los ojos.
Ahora solo se oculta arriba si su sprite no es un spr_face* (el caso de Flowey); los
spr_face* se copian abajo y no se dibujan arriba.

## v44: retratos sin parpadeo arriba

Arriba el retrato se escondía solo si en el paso anterior había un texto en pantalla.
Entre páginas del diálogo hay un paso sin texto, y el retrato aparecía arriba un instante.
Ahora los retratos (spr_face* y obj_face*) nunca se dibujan arriba en modo "solo abajo".

## v45: menú de título solo abajo

En room_intromenu el texto del menú (y las pantallas de instrucciones y de nombre) se
dibuja solo en la pantalla de abajo, hasta 2x de tamaño. La línea del copyright (y >= 220)
queda solo arriba y no cuenta para el tamaño de abajo. Con dialogos-arriba.txt no cambia nada.

## v46: diálogos con opciones

Los textos con opciones (código \C, p. ej. "Sure / How to exit the RUINS") no van por el
escritor nativo sino por el bytecode, que usa draw_text: salían arriba como texto de menú.
Ahora native_writer_draw marca dsi_subtext_fallback_writer y ese texto (y el corazón de las
opciones) solo se dibuja abajo. Abajo el retrato cuenta en el tamaño del primer texto también
cuando es texto de menú, así no tapa ni borra las primeras letras.

## v47: cuadro de combate abajo

Mientras el cuadro de la batalla mide como mucho 430x330 (fase de ataque; el de los menús
mide ~575 de ancho), el cuadro, el corazón y las balas se dibujan en la pantalla de abajo a
0.6 de su tamaño (arriba eran 0.4), centrados en el cuadro: una ventana de 427x320 unidades.
Arriba siguen los enemigos (hijos de obj_monsterparent), los botones, el fondo, el HUD
(obj_hpname) y los textos. Un sprite de otro objeto que no cae en la ventana se queda arriba.

- game.cpp dsi_battle_frame: busca obj_lborder/rborder/uborder/dborder y obj_battlecontroller,
  decide la fase y marca dsi_battle_routing mientras dibuja cada instancia que va abajo.
- assets.cpp GameAssets::blit: con dsi_battle_routing y el sprite en la ventana, lee sus
  texeles RGB5A1 del texpack (caché propia de 192 KB) y llama a dsi_battle_blit.
- subtext.cpp: BG2 del motor sub es un bitmap de 8 bits (paleta RGB 3-3-2) en VRAM C 0-48 KB;
  la consola se movió a 48-64 KB (mapa en 62 KB). Se dibuja en RAM y se copia por DMA 3 solo
  las filas tocadas. El texto (BG3) va encima con fondo opaco; mientras hay texto el combate
  baja para que no tape el cuadro. La línea de estado (texto de menú) no va abajo en esa fase.
- Coste en el simulador: ~1-2 ms por paso en la fase de ataque.

## v48: combate de Toriel con muchas balas

En el ataque de fuego de Toriel (~59 blt_minihelix) un paso costaba ~65 ms en el simulador
(fotogramas 950-1000); ahora ~39 ms. El resto del combate baja de ~19 a ~17 ms.

- game.cpp: blt_minihelix_Step_0 nativo (native_minihelix_step), escribe hspeed/speed/direction
  por los punteros de ensure_cached_vars. Volcado de x, y, h, hspeed, speed y direction de cada
  bala en 1400 pasos idéntico con y sin REGML_NO_NATIVE.
- game.cpp colisiones (camino sin rejilla): lista compacta del objeto de cada instancia; los
  pares cuyo objeto no tiene evento de colisión se saltan sin leer la instancia. La lista se
  vuelve a tomar después de cualquier evento.
- game.cpp bounds: memoria de 8 cajas (la menos usada se reemplaza), con clave en los bits de
  x, y, escalas, ángulo y sprite/máscara; se vacía con sprite_add, sprite_delete,
  sprite_set_offset y sprite_create_from_surface. Cada bala se prueba contra el corazón y
  los cuatro bordes.
- linker.cpp program_budget_exceeded: mallinfo como mucho cada 32 pasos (o tras 64 KB
  de cambio), antes cada 256 llamadas (~8% del paso).
- subtext.cpp dsi_battle_blit: camino rápido sin ángulo, tinte ni tramado.

## v49: manos de Toriel y corazón del menú abajo

- assets.cpp draw_sprite_part: con dsi_battle_routing y el combate abajo no usa la GPU de arriba
  y pasa por blit. Las manos de Toriel (blt_handbullet1/2) se dibujan con draw_self_border ->
  draw_sprite_part y por eso se quedaban arriba.
- assets.cpp blit: durante los ataques, un sprite de una instancia que va abajo y cae fuera de la
  ventana de abajo no se dibuja arriba (antes el fuego que entraba se veía arriba primero).
- subtext.cpp: el corazón (spr_heart, icono) se coloca junto a las opciones de un menú de
  combate, que escribe un text writer (antes solo junto a texto de menú). Con el corazón allí y
  fuera de los ataques no se dibuja arriba (icon_beside_writer).

## v50: el resto del combate abajo

- Formas de una instancia que va abajo (draw_rectangle, draw_line(_width), draw_triangle,
  draw_circle, draw_ellipse) se dibujan en la ventana de abajo (subtext.cpp dsi_battle_rect/line/
  triangle/ellipse: polígono convexo relleno, al menos un píxel de grosor, alpha < 0.75 tramado,
  < 0.25 no se dibuja). Las usan huesos de plataforma, líneas de aviso, láseres, lanzas de Undyne.
- La fase de ataque también es el turno del monstruo (global.mnfight 1 o 2), con el cuadro de
  cualquier tamaño (Papyrus usa uno ancho). La escala de abajo es 0.6 o menos, para que el cuadro
  quepa: g_battle.scale.
- Falta: texto dibujado por balas (draw_text) y superficies; siguen arriba.

## v51: Snowdin (sala de la bola de nieve) más fluido

Sala room_tundra7 (760x580, 1471 tiles, ~200 instancias). Simulador con modelo de caché,
jugador junto al hoyo: 34.7 ms por frame antes, 27.1 después (la consola marcaba ~61 ms).

- bounds: caché de 2 entradas por instancia en vez de 8 globales (muchos sólidos fallaban
  siempre). Clave por bit_cast (memcpy era llamada a biblioteca). bounds_memo_clear sube una
  generación.
- Tiles: tramos de hasta 16 tiles seguidos de la misma profundidad y como mucho 96 px de lado
  (build_tile_chunks). Si la caja del tramo está fuera de la vista, se salta entero. Solo con
  las mismas condiciones en que tile_offscreen descartaría cada tile; cualquier llamada
  tile_*/layer_* invalida los tramos.
- Orden de dibujo: si solo cambian profundidades, ordenación por inserción (casi ordenado);
  std::sort si hay muchos movimientos o la lista es nueva.
- Eventos de teclado: held/pressed alineados a 8 y leídos por palabra; el memcpy era una
  llamada por palabra (unas 4000 por frame en esta sala).
- Queda: alarmas (12 lecturas dispersas por instancia, ~0.7 ms), eventos (685/frame),
  colisiones (238/frame), dibujo de ~350 tiles visibles.

## v52: colisiones solo con lo cercano

Misma sala (room_tundra7), simulador: 27.1 ms (v51) → 22.5 ms. 360 frames de prueba
(patear la bola, caminar, chocar con paredes) salen idénticos píxel a píxel a v51.

- Los scripts de la bola de nieve (obj_rollsnow) son poco (~0.65 ms); el coste es el motor
  recorriendo ~200 instancias, casi todas sólidos sin código (75 obj_golfedge, 42
  obj_solidsmall...).
- Eventos de colisión: con pocas fuentes (paso "brute force") cada fuente probaba todas las
  instancias (238 collides/frame). Ahora toma candidatos de la rejilla espacial que ya usa
  place_meeting (spatial_order = índice en collision_instances), en el mismo orden. Si un
  evento cambia la geometría, el resto se prueba entero como antes; si un candidato no cuadra,
  pasa al recorrido completo.
- Alarmas: se saltan instancias de objetos sin ningún evento (ni heredado): no tienen alarma
  que disparar ni código propio que las lea.
- Tile: campos usados al dibujar juntos al principio del struct; con tiles_generation sin
  cambios no se vuelven a comparar x, y, escala.

## v53: nieve de Snowdin (room_tundra_snowpuzz)

La sala del cuadro lleno de bolitas de nieve, simulador (frames 50-100): 270 ms → 25.0 ms.
Nativo y bytecode (REGML_NO_NATIVE=1) dan las mismas capturas en 700 frames de caminata
aleatoria (con encuentro), y las mismas que v52.

- obj_snowfloor Draw (25 bolitas por parche, 16 parches) corre en nativo
  (native_snowfloor_draw), con la misma lógica de GML: colisión con obj_mainchara,
  empuje, random() en el mismo orden, flag[64]. Todo se comprueba antes de cambiar nada;
  cualquier cosa rara vuelve al bytecode.
- Los punteros a los elementos de los arreglos se guardan por instancia mientras el arreglo
  sea el mismo (ArrayValue::serial) y no cambien sus elementos (Elements::structure).
  Las variables (snowx..., moving, flag) también, con el serial de VariableStore.
- Círculos en enteros: octágono de 3 quads con un solo multiplicado; las 25 bolitas de un
  parche se mandan juntas a la GPU (dsi_gpu_circles_v16, código ARM).
- Motor: los eventos de step y de dibujo (pre/begin/end/post/GUI) y de teclado solo se
  llaman si el objeto los tiene; teclado salta grupos de teclas sin pulsar
  (active_key_words); tiles comparan profundidad en enteros.

## v54: ataques del combate

Simulador DSi, combates pesados (2500 frames con flechas al azar, promedio en ms):
Asriel 255 209 → 94, Asgore 101 160 → 94, Asgore 100 108 → 69, Asriel final 256 84 → 53,
Toriel/Asgore falsos 90 84 → 74, Mettaton EX 81 68 → 60, pájaro 83 55 → 48, Sans 95 48 → 36,
Glyde 135 46 → 40. Ningún crash en los 18 grupos medidos. Nativo y bytecode
(REGML_NO_NATIVE=1) dan las mismas capturas en 13 grupos (2 a 4 frames cada uno).

- dsi_battle_blit (sprites de la pantalla de abajo) en ARM, un bucle por caso: GCC
  volvía a comparar `alpha < 0.75` en coma flotante por software en cada píxel. Sin giro:
  columnas dentro de la textura calculadas una vez, color por tablas.
- Caché de texels del combate: 384 KB, sale lo menos usado (antes se vaciaba entera).
  draw_sprite_part abajo usa la región entera (con stride) en vez de leer un recorte
  nuevo de la SD cada frame. Una región más grande que media caché (el fondo de Asriel,
  1280×480) se guarda con 1 de cada N texels: su arte es de bloques grandes.
- Polígonos de la pantalla de abajo (líneas, rectángulos) en 16.16 fijo y memset.
- Nativos (por hash de bytecode, con la misma lógica de GML): obj_sinefire_asghelix y
  obj_orangeparticle Step (Asgore), obj_cfire Step, obj_strangeman_butterfly Step,
  script draw_self_border_true (huesos de Sans y otros dentro de la caja). El choque con
  el corazón (collision_rectangle con 744) se hace directo, igual que el built-in.
- Pendiente: el arranque del combate (~350 ms un frame), ultimatrail (arreglos), Mettaton
  EX (motor), y todo lo que sigue por encima de 28 ms.

## v55: combates en general

Simulador DSi, mismos combates (2500 frames, promedio en ms, v54 → v55):
Asriel 255 94 → 87, Asgore 101 94 → 83, Asgore 100 69 → 61, Asriel final 256 53 → 46,
Toriel/Asgore falsos 90 74 → 42, Mettaton EX 81 60 → 51, pájaro 83 48 → 41, Sans 95 36 → 34,
Glyde 135 40 → 35, 133 47 → 42, 68 39 → 36, 128 35 → 31, 79 35 → 32, 60 30 → 28,
22 25 → 24, 51 26 → 24, 93 28 → 27, 41 24 → 23. Ningún crash en los 18 grupos.

- scr_gettext nativo: el bytecode recorría el texto letra por letra (string_copy por
  letra) buscando `\[C]`, `\[G]`, `\[1]`..; ahora se busca de una vez. Lo usan todos los
  combates (los números de la interfaz) y los diálogos. Comprobado contra el bytecode en
  3200 llamadas (REGML_CHECK_GETTEXT, quitado): 0 diferencias.
- ossafe_fill_rectangle nativo cuando lo llama el bytecode (Mettaton lo llama decenas de
  veces por frame).
- Nativos de una línea que corren cientos de balas: obj_mettlightning_pl Step
  (image_angle = direction), obj_asgorebulparent End Step (destruirse con turntimer < 0),
  obj_ultimabullet Draw (draw_sprite_ext con sus variables), obj_strangetangle Draw.
- Los nativos de scripts van en una función aparte: execute() está en el ITCM, que quedó
  sin sitio (48 bytes de más).
- Sprites abajo sin giro: las columnas dentro de la textura se calculan una vez (sin
  comprobar cada píxel). Con giro: para cada fila, el tramo de píxeles cuya textura cae
  dentro (dos divisiones por fila en vez de dos comparaciones por píxel). Pantalla de abajo
  igual byte a byte en el simulador (1289 capturas).
- sin y cos recordados (128 entradas cada uno, -Wl,--wrap=sin,--wrap=cos): el valor es el
  de picolibc (unos 17 us por llamada en la DSi), y el mismo ángulo se repite (la caja de
  colisión y el dibujo del mismo sprite, balas iguales).
- Caché de variables del VM con 2 vías: con una, las direcciones de memoria decidían qué
  variables se pisaban y Asriel variaba ±5 ms entre compilaciones iguales.
- Probado y descartado: mantener la rejilla espacial entre frames en vez de rehacerla
  (cada bala movida la actualizaba: 101 subió de 83 a 100 ms).
- Pendiente: el motor por instancia (Asgore y Asriel tienen ~300 balas), dibujar muchos
  sprites, el arranque del combate (~300 ms un frame).

## v56: Mettaton EX y balas giradas

Simulador DSi, mismos combates (2500 frames, promedio en ms, v55 → v56):
Mettaton EX 81 51 → 43 (su turno de rayos, con 180 balas: 111 → 97), Asriel 255 87 → 76,
Asgore 101 83 → 75, Asgore 100 61 → 57, pájaro 83 41 → 36, Asriel final 256 46 → 45,
Toriel/Asgore falsos 90 42 → 41. Recorrido de prueba (Loox): 18.3 → 17.9 ms de media,
frames de más de 28 ms 18 → 13. Ningún crash en 16 combates de 2500 frames.

- obj_ratingsmaster Draw nativo (el medidor de ratings de Mettaton EX, un tercio de su
  frame): todo se lee y comprueba antes del primer dibujo; builtins y scripts por
  call_with_target, como el bytecode. native_event recibe ahora `other` (event_user lo pasa).
- Colisiones con muchas fuentes y pocos objetivos (los 180 rayos contra el corazón): cada
  fuente prueba solo las instancias cuyo objeto tiene evento con alguna fuente, en orden,
  sin construir la rejilla de todas. Como la rejilla, prepara las variables en caché de cada
  instancia (sin eso, el combate de Sans 95 cambiaba).
- Cajas de sprites girados: cada instancia guarda el seno y coseno de su último ángulo (en
  grados: la división a radianes cuesta 4 us); la caja de la pantalla de abajo tiene una
  tabla de 256 ángulos. La memoria de sin/cos pasa de 128 a 512 entradas.
- Velocidad y dirección del paso de movimiento: por instancia, el último hspeed/vspeed y su
  resultado (raíz y atan2 solo cuando cambian).
- native_slots (punteros a variables por instancia, según serial()), rejilla espacial por
  fuerza bruta en las 3 primeras consultas de un frame, tiras espejadas de Asriel por la ruta
  rápida, y la caché de texeles de combate se vacía cuando falta memoria.
- Probado y descartado: sin/cos de fdlibm (1 ulp distinto en el 2.9% de las llamadas),
  caché de texeles de 640 KB (sin ganancia).
- Comprobado: capturas iguales al binario anterior en 16 combates (900/1500/2300 frames),
  nativo igual al bytecode, pantalla de abajo igual byte a byte (1671 capturas), 8/8 tests.
- Pendiente: Asgore y Asriel siguen 2.5-3 veces por encima de 28 ms (cientos de balas).

## v57: burbujas largas y sala de bolitas

- Subtext (DSi): las burbujas de los monstruos en combate se reacomodan
  (`reflow`) cuando el juego las parte a mano en columnas estrechas: las
  palabras se vuelven a colocar en líneas del ancho real de la pantalla de
  abajo. Los menús y las listas tipo "* Revisar" no se tocan.
- Subtext: si el texto sigue sin caber en alto se reduce un poco
  (límite vertical en `lay_out`), en lugar de salirse de la pantalla.
- Arreglada una regresión de la v56 en room_tundra_snowpuzz: la búsqueda
  por fuerza bruta de las 3 primeras consultas sólo se usa el frame justo
  después de que cambie el número de instancias; después se reconstruye la
  rejilla. Sala de bolitas andando: 29,4 → 25,0 ms de media en el simulador.
- Combates sin cambios de comportamiento (cmpbin igual en 17 grupos,
  hostcheck 8/8 y los 6 hashes).

## v58: salas de hielo, puzzles y el puente

- Rejilla de colisiones: la memoria de huellas (footprints) ya no se tira en
  cada frame; vale mientras la instancia (con su id), su geometry_serial y
  sus sprites no cambien. room_tundra_icehole: 5,5 ms menos por frame.
- La rejilla espacial se mantiene al destruir instancias (se quitan las
  muertas y se renumera spatial_order) mientras compense: si en un frame se
  movieron más de 32 + 16 × consultas instancias, se tira como antes (los
  combates mueven cientos de balas y preguntan una o dos veces).
- Nativos nuevos (con su hash, y la VM si algo no cuadra):
  obj_xoxo Step (casillas X/O), obj_specialtile Draw (puzzles de casillas),
  obj_waterdivot_test Step (nieve a la deriva del puente y el pueblo) y el
  script scr_depth (lo llama casi todo lo que camina).
- Simulador (andando): xoxosmall 25,4 → 18,6 ms; xoxopuzz 24,4 → 20,3;
  icehole 59 → 19 frames de más de 28 ms; dangerbridge 31,2 → 27,0 ms
  (339 → 3 frames de más de 28 ms); pueblo (lado de la biblioteca)
  171 → 16 frames de más de 28 ms. Combates sin cambios.
- Comprobado: capturas iguales al binario anterior en salas de Snowdin,
  Waterfall, Hotland y Ruinas, y en 18 grupos de combate; hostcheck 8/8.

## v59: optimización general (Waterfall y Hotland)

- Rejilla espacial: tabla propia con direccionamiento abierto (sin
  unordered_map ni un nodo por celda). Si se acumulan celdas viejas (más de
  4 × instancias + 512) se tira y se rehace; por encima de 2048 celdas
  devuelve la memoria al limpiarse.
- Orden de la rejilla de colisiones: las celdas negativas (vapor y balas
  justo fuera del borde izquierdo o superior) ya no mandan todo a std::sort;
  cada eje se ordena con las celdas >= 0 primero y las negativas después.
- Tiles: tile_layer_shift/hide/show ya no invalidan las cachés de tiles; el
  recorte fuera de pantalla y el camino rápido DSi funcionan con capas
  desplazadas (desplazamiento memorizado por capa, tile_offsets_serial).
- Imágenes enormes (el fondo de Asriel, 1280 × 480): para la GPU se leen
  saltando filas y columnas (como mucho 320 KB) en vez de pedir 1,2 MB de
  una vez. Con el montón fragmentado esa lectura fallaba en cada frame y se
  decodificaba el PNG: Asriel subía a 1,5 s por frame.
- Nativos nuevos: obj_normaldrop Step, obj_normalplink Step, Draw de
  obj_waterfall_waterfall y obj_brightwaterfall, obj_glowparticle_1 Step,
  obj_bouncersteam Step, obj_spiderstrand Step_2 y Draw.
- Simulador (andando, ms de media): preundyne 122 → 36,5; nicecream
  111 → 65; walkandbranch2 106 → 85; spidershop 105 → 84; fire_savepoint2
  78 → 41; water_dock 63 → 33; undynebridgeend 59 → 31; water_shoe 54 → 37;
  water12 50 → 32; water2 46 → 31; waterfall4 41 → 22; trashzone1 41 → 24.
  Combates: Mettaton EX 43,6; Asgore 75,9; Asriel 76,3 (iguales a v58).
- Comprobado: capturas iguales con y sin nativos y frente a v58 en las salas
  de Waterfall y Hotland probadas, 17 grupos de combate iguales, hostcheck
  8/8, Loox 17,3 ms sin cuelgues.
- Pendiente: castle_prebarrier (scr_colorcycle), lluvia de Waterfall,
  fire_lasers1, water_redacted.

## v60: sala de entrada al hielo y colisiones

- Colisiones con pocos objetivos: cada objeto de origen recorre solo sus
  propios objetivos (los de la unión con los que tiene evento, en orden).
  Antes, si la unión pasaba de 16 se construía la rejilla de las 253
  instancias cada frame (el jugador en room_tundra_iceentrance tiene eventos
  con unas 36 paredes y puertas; los 56 agujeros solo con el jugador). El
  límite sube a 96 y el veredicto por objeto usa un sello por objeto en vez
  de una búsqueda lineal.
- Rejilla espacial: si una instancia que se mueve sigue sobre las mismas
  celdas, no se saca ni se vuelve a meter (las consultas ordenan por
  instancia, así que su sitio en el cubo no importa).
- Simulador, entrando desde room_tundra_icehole: iceentrance 42,5 → 39,1 ms
  (instrucciones; el modelo de caché: colisiones 5,4 → 3,4 ms). El pueblo
  sigue en ~38 ms: lo pesado ahí es dibujar ~240 tiles (3,6 ms), el bucle de
  step (4,1 ms) y los scripts.
- Comprobado: capturas iguales a v58 en salas de Snowdin (puente, pueblo,
  hielo, bolitas, xoxo), Waterfall, Hotland y Ruinas; 17 grupos de combate
  iguales; hostcheck 8/8; Loox 17,3 ms.

## v61: fondos de sala (GameMaker 1.4) y texturas que no caben

- Los ocho fondos de sala de GameMaker 1.4 ya existen como background_visible,
  background_index, background_x/y, background_htiled/vtiled,
  background_hspeed/vspeed, background_alpha y background_blend (claves
  "nombre[n]" del motor, puestas al entrar en la sala). Se dibujan en mosaico
  sobre la vista, se mueven con su velocidad y respetan alpha. Antes solo se
  dibujaban los activados en la sala, sin mosaico, e ignorando lo que cambia
  el código: el cielo de Snowdin (obj_backgrounder_tundra, bg_tb) salía del
  color de la sala (amarillo). 15 salas cambian (bosques de Snowdin, castillo
  de Waterfall, muros de Hotland, panorama del castillo, casa de los
  hermanos con background_alpha); las otras 321 salen igual.
- GPU: si una textura no cabe en la VRAM (aunque haya bytes libres, en
  trozos), se vuelve a intentar a la mitad de tamaño en vez de fallar y
  leerse otra vez de la SD cada frame (x=600 en la consola). La textura
  reducida queda marcada (vram_limited) para no pedir agrandarse.
  upload_rgb5a1_texture ya no deja de reintentar en 128 KB.
- Simulador: pueblo 38,0 → 39,2 ms (dibuja el cielo); combates iguales a
  v60; Loox 17,9 ms. Papyrus (grupo 27) 17,9 ms de media en el simulador.

## v62: pueblo de Snowdin más ligero

- Tiles: una rejilla de celdas de 64 px por sala (las de más de 128 tiles).
  Cada frame se marcan en un mapa de bits los tiles de las celdas que toca la
  vista (con su propia caja) y el bucle salta de uno marcado al siguiente, en
  el mismo orden. El pueblo tiene 1640 tiles desordenados y antes se
  recorrían todos en trozos de 16.
- Alarmas: como en GameMaker (HandleAlarm del runner HTML5), una alarma solo
  cuenta hacia atrás si el objeto o un padre tiene su evento. Se precalcula
  por objeto (alarm_events) y se saltan las 12 lecturas dispersas por
  instancia. También has_outside_room_event precalculado.
- Claves del motor: EngineKeysCache / EngineRefCache recuerdan si una clave
  global existe (o su puntero) mientras el almacén no cambie (serial + size).
  Lo usan las comprobaciones de los scripts nativos (scr_depth, divot, etc.)
  y los fondos de sala (unas 40 búsquedas por frame menos).
- scr_depth nativo usa las variables en caché (depth, sprite_index,
  image_yscale) en vez de buscarlas.
- Simulador (pueblo, modelo de caché): 28,8 → 24,1 ms; instrucciones
  36,9 → 34,2. Loox 17,6 ms. Mismas capturas en las 336 salas y 10 combates
  iguales; hostcheck 8/8.
- v62b/v62c (GPU): la proyección se estira medio píxel para cubrir la última
  fila (salía una línea amarilla con el color de la sala). El primer
  rectángulo opaco que llena la pantalla (el color de la sala) va al plano
  trasero del 3D en vez de ser un polígono: una capa menos en cada línea. Si
  ningún frame lo pone, el plano trasero vuelve a negro. El HUD añade
  g=polígonos/vértices (máximo del intervalo; límite 2048/6144) y l= (líneas
  de margen mínimas del búfer de líneas; 0 = rayas negras).

## v63: optimización general

- Pases de dibujo (pre, begin, end, post, GUI…): bits por objeto
  (draw_pass_events) en vez de una búsqueda binaria por instancia y pase
  (unas 340 por frame en el pueblo).
- native_event: los códigos sin versión nativa se marcan una vez
  (native_event_none) y se saltan la cadena de ~40 comparaciones en cada
  evento.
- update_mouse_state usa referencias del motor en caché (9 búsquedas menos
  por frame).
- store_double no reescribe un double igual (no ensucia la caché en
  instancias quietas); xprevious/yprevious se copian sin la visita genérica
  del variant.
- Rejilla de tiles: no se vuelve a marcar si la vista no cambió; el ctz de 64
  bits (llamada a librería en el ARM9) pasa a dos de 32.
- Simulador (modelo de caché): pueblo 24,1 → 22,5 ms; entrada de hielo
  (instrucciones) 39,7 → 32,8; combates 27/81/101/255: 17,4 / 42,5 / 74,7 /
  74,7 (antes 17,9 / 43,2 / 76,3 / 75,6). Loox 17,2 ms. Capturas iguales en
  336 salas y 20 pruebas de combate; hostcheck 8/8.

## v64: Cascada y lluvia

- Nativos nuevos (comparados con el bytecode en capturas):
  - obj_waterstar_bg User 0 (las estrellas del fondo de Cascada, ~70 por
    frame): en doubles con las mismas comparaciones con épsilon.
  - obj_normaldrop User 1 (la gota que cae: 3 salpicaduras y se destruye) y
    obj_normalplink Create (dirección, velocidad, gravedad, scr_depth).
  - Las lecturas de view_xview[i] y demás arrays del motor desde el bytecode
    usan una caché de referencias.
- Punteros de los nativos a las variables de cada instancia guardados en la
  propia instancia mientras su tabla no borre nada (var_slots).
- make(): las 44 variables de una instancia nueva van directas a la tabla
  ya reservada (antes se construía otra tabla y se copiaba; las alarmas
  pasaban por el internado con mutex).
- Tablas de variables con cubetas potencia de dos (una máscara en vez de una
  división, que en el ARM9 es una llamada a librería), hash guardado en cada
  nodo y FNV-1a como hash (el de libstdc++ hacía memcpy por cada palabra).
  _arm_fixunsdfsi sale del ITCM para que quepa.
- Consulta espacial sin rejilla: una prueba barata por radio descarta las
  instancias lejos de la consulta antes de calcular su caja.
- Orden de dibujo con claves enteras (la profundidad como entero ordenable)
  en vez de comparaciones de doubles.
- Simulador (modelo de caché): room_water_waterfall3 44,9 → 25,6 ms;
  waterfall4 con lluvia 55,1 → 44,0. Combates 27/81/101/255: 17,1 / 41,5 /
  68,9 / 73,4. Loox 16,4 ms (10 frames > 28, antes 14). Capturas iguales en
  336 salas y 20 pruebas de combate; hostcheck 8/8.

## v65: Lava de Hotland

- La onda de calor de la lava (obj_lavawaver) dibuja 20 filas de tiras por frame. Cada fila ya iba
  en un solo lote a la GPU; ahora la primera tira tambien entra al lote cuando la imagen ya esta
  en cache, y las cuentas de posicion se guardan por eje (las tiras repiten x e y), asi se evita
  repetir la aritmetica de coma flotante por software.
- dsi_gpu_cached_sub_image_many guarda tambien los resultados por eje.
- Eventos de teclado: el bucle salta directo a las teclas activas.
- Se probo una copia "indexada" de las texturas del combate: duplicaba la memoria de esa cache,
  echaba texturas y algunos frames subian de 20 a 31 ms. Descartada.
- Medidas (simulador): room_fire_lasers1/fire7 42.7 -> 35.5 ms; Loox 16.4 -> 16.3 ms de media,
  9 frames sobre 28 ms (antes 10), sin crash. Las 336 salas dan el mismo dibujo que v61.

## v66: parche en espanol (UTES 1.1)

El parche de Undertale-Spanish (xdelta sobre el data.win de Steam 1.08) ahora carga y se juega:
- El enlazador ya no rechaza una cadena de referencias cuyo ultimo eslabon nombra otra cadena
  (el runner de GameMaker no lo lee; el parche deja keyboard_lastkey apuntando a la cadena 0).
  Solo se rechaza un indice fuera de la tabla.
- font_get_name; asset_get_index encuentra fuentes y scripts (el parche busca textdata_es y
  fnt_*_es por nombre) y guarda las respuestas (scr_setfont lo pide por cada letra: 700 ms por
  frame en la DSi sin la cache).
- Textos en Latin-1: una cadena cuyos caracteres son todos <= U+00FF (a, e, n con tilde, signos
  de apertura) se guarda con un byte por letra al leerla del data.win, asi las fuentes de 256
  glifos y las funciones de cadenas (que cuentan bytes) funcionan. El japones sigue en UTF-8.
- La tabla de textos (textdata_*) admite indices de mas de 16 bits (el parche tiene 79.155
  cadenas) y textdata_es; scr_gettext nativo lee text_data_<idioma>.
- Los nativos se reconocen tambien por un hash "canonico" (nombres de variables, funciones y
  textos en vez de sus indices): el parche renumera todo y apagaba 37 de 40 nativos.
  src/native_canonical.inc tiene los del juego original (REGML_NATIVE_CANON=1 los imprime).
- Pendiente: el escritor de dialogos del parche cambia el espaciado de letras; el nativo solo
  copia el ingles, asi que en espanol el dialogo corre en bytecode (~48 ms de media en el
  simulador frente a 16 ms en ingles).
- Los miembros nuevos de Impl van al final: uno al principio movia los desplazamientos que usa
  el interprete y el ITCM se pasaba por 80 bytes.

## v67: escritor nativo para el parche en espanol

The Spanish patch replaces `obj_base_writer_Draw_0`, `scr_setfont` and adds
`scr_assetGet`, so the native writer was off and every letter ran as bytecode
(DSi sim, Ruins dialogue: avg 47.8 ms, 658 frames over 28 ms).

- `detect_native_writer` accepts the patched trio by canonical hash and sets
  `native_writer_patched`.
- In that mode the native writer runs for any language but "ja", uses the
  patch's letter nudge tables for fonts 8 and 9, writes `extraSpacing`,
  `spaceToAdd`, `charDifference` and `mySpacing` as the patch does, and picks
  the font as the patched `scr_setfont` does (`<font>_<lang>` when it exists,
  cached).
- It falls back to bytecode when `extraSpacing` > 0 (only Cyrillic letters raise
  it) or when it is unset and object 155 exists with font 1 or 2.

Results:
- Spanish, natives on vs off: same screenshots.
- DSi sim, Spanish, same run: avg 19.1 ms, 65 frames over 28 ms. The remaining
  ones are room loads and the battle.
- English: no change (bgcmp 336 rooms SAME, hostcheck hashes the same).

## v68

- Texturas con paleta (4/8 bpp) en gpu.cpp: en el pueblo de Snowdin la VRAM se llenaba y las casas/arboles se reducian (pixelados) y quedaban huecos con el color de fondo amarillo de la sala. Ahora caben todas (cielo 512x256, 0 reducciones en el sim).
- Bancos E/F/G como VRAM de paletas. Reintento de texturas reducidas tras 8 frames (max 3).

## v69

Medido en el simulador (`tools/sim`), no en una consola.

- **Memoria:** el "out of memory" al entrar y salir de combates se reprodujo quitando 1280 KB y ya no pasa; 4 combates seguidos por sala dejan 3,3-4 MB libres. Mascaras de colision bajo demanda, listas de tiles compactas, referencias del bytecode empaquetadas, tablas de variables recicladas.
- **Escenarios:** la rejilla de tiles (solo se dibuja lo que se ve) funciona tambien en salas con capas que se desplazan. El desplazamiento de las capas se reinicia al entrar en una sala (antes el fondo podia volver descolocado).
- **Particulas:** lluvia, salpicaduras, polen, brillos, hierba y cascadas en nativo. En la DSi la lluvia tiene menos gotas (la mitad de las de obj_rainer) y 2 salpicaduras por gota en vez de 3.
- **Dialogos con `\M`** (cientos en Waterfall): antes los dibujaba el bytecode, 96 ms por frame con el texto completo.
- **Fondo de lava** (obj_hotlandparalava): 33 ms menos por frame.
- 61 salas de Waterfall: media 22,3 -> 16,0 ms; ninguna peor. Quedan sobre 28 ms: waterfall 29,1, nicecream 28,3, water16A 29,6.
- Pendiente: Mettaton EX (grupo 81, 35 ms), Asgore (101, 66 ms), Asriel (255, 55 ms), grupo 36 (obj_iceteeth, 46 ms).

## v70

Combates. Medido en el simulador (grupos de ataque de 900 frames), no en una consola.

- **Sprites de combate:** su sitio, recorte y giro en la pantalla de abajo se calculan en enteros (`dsi_battle_place` / `dsi_battle_put`). Los velos y bordes estirados se rellenan de 4 en 4 pixeles (un velo negro a pantalla completa costaba 8 ms). El fondo de Asriel se pinta de delante a atras y cada pixel se calcula una vez (`dsi_battle_behind`).
- **Nativos nuevos** en `src/battle_natives.inc`: huesos, blasters, balas y cuerpos de los enemigos, caja de combate, barra de vida (tambien la del parche en espanol), texto (salto de linea, Step y alarma del escritor).
- **`var_slots`:** una variable que aun no existia la primera vez se quedaba como ausente y el nativo no volvia a correr. Ahora se busca otra vez si la tabla crece.
- **Indice de instancias:** cuando muere un objeto se renumera en vez de rehacerse (3 ms con 300 balas). Vale para todo el juego.
- **Cierre corregido:** buscar un recurso por nombre fallaba si `sprite_delete` habia dejado un hueco. Con el parche en espanol cerraba el combate de Monster Kid.
- **112 grupos de ataque:** media 25,3 -> 16,0 ms; frames sobre 28 ms 24935 -> 4520; ninguno empeora. Con media sobre 28 ms habia 33 y quedan 2: Asgore (101, 44,3) y Asriel final (256, 28,9). Picos: Asriel (255) llega a ~50 ms en el ataque con el fondo de tiras.
- 61 salas de Waterfall: media 16,0 -> 14,2 ms.
- Comprobado en PC: los 112 combates dan las mismas variables e imagen con y sin nativos, en ingles y con el parche en espanol; 336 salas iguales.

## v71

Nitidez. Medido en el simulador, no en una consola.

- **Pack de texturas al 100 %** (`pack-dsi`, `--scale 1` por defecto; antes 0,8): al 80 % faltaban pixeles desde el archivo (15x16 quedaba en 12x13).
- **Mapa:** la pantalla de arriba muestra 256x192 de la vista de 320x240, un texel por pixel (`dsi_map_window` en game.cpp). Sigue a Frisk dentro de la vista; las variables `view_*` del juego no cambian. Arrastrar en la pantalla tactil mueve la ventana hasta los bordes de esa vista; L o cambiar de sala la devuelve. Las vistas de otro tamano (combates) y las salas sin obj_mainchara (tiendas, titulo) se ven enteras: ahi las texturas se encogen al subirlas a la VRAM.
- **Fila de pixeles perdida:** la GPU muestreaba justo en el borde entre dos texeles y un sprite podia quedar un pixel mas pequeno que su textura; se perdia, por ejemplo, la fila de los ojos de Frisk. Ahora se muestrea en el centro y el sprite recupera ese pixel (`align_axis`).
- **Combates (pantalla de abajo):** escala 0,6 -> 0,5 (un texel por pixel con el pack nuevo) y la caja mas abajo, para que el enemigo quepa entero.
- 26 salas de todas las zonas: media 15,7 -> 15,2 ms. 112 grupos de ataque: media igual (15,9 ms); el combate final de Asriel (256) sube de 28,9 a 36,5 ms porque ahora se dibujan sus alas enteras. Asgore (101) 45,1.

## v72

Menus en la pantalla de abajo. Medido en el simulador, no en una consola.

- **Opciones borrosas ("Si/No"):** el texto de menu se ampliaba a 1,25 y sus trazos de un pixel se mezclaban. Ahora solo hay tamanos enteros (1x o 2x). Una linea algo mas ancha que la pantalla junta sus letras en vez de encogerlas (`Placement::squeeze`).
- **Ventana de menu** (`dsi_menu_begin` en subtext.cpp, `dsi_menu_route` en game.cpp): lo que dibujan obj_overworldcontroller (objetos, estado, telefono, guardar), obj_itemswapper (caja), los paneles de ascensor, obj_golddisplay, las cinco tiendas y las opciones va a la BG2 de abajo y no arriba. Las posiciones se escalan para caber; las letras no. Se anota lo dibujado y solo se repinta cuando cambia (48 KB de RAM durante ese repintado).
- En las tiendas, arriba queda en negro la mitad que tapaba la ventana. Si un nombre no cabe en su columna, se juntan sus letras.
- Al abrir el menu hay un frame suelto mas largo (34,7 ms en el pueblo de Snowdin).
- **Persecucion de Undyne sin lanzas:** `collision_point`, `collision_rectangle` y `collision_line` ignoraban el argumento `prec` y miraban solo la caja del sprite. obj_nospear (el vacio alrededor de los puentes) es un sprite de 97x62 ampliado 20 veces con el camino recortado: cada lanza se creia sobre el vacio y se destruia al nacer. Ahora se mira la mascara (`mask_touches`). Lo usan ademas las lanzas que siguen al corazon: rozar la esquina de su caja ya no hace dano.

## v73: persecuciones de Undyne

room_water_undynebridge tiene ~260 instancias, casi todas muros. En el simulador la parte de la
persecucion con mas gasto baja de 23,6 a 15,2 ms de media (toda la prueba: 18,9 -> 13,5 ms).

- **Chocar con un muro:** tras cada choque la geometria cambia y el resto de la sala se miraba
  instancia por instancia. Ahora se pregunta otra vez a la rejilla y se sigue con las cercanas
  posteriores, en el mismo orden.
- **`collision_point` / `_rectangle` / `_line`** usan la rejilla (`visit_collision_targets`) si el
  objeto buscado tiene 24 instancias o mas. obj_mainchara lo hace en cada Step con obj_solidparent.
- **Muros quietos (`Instance::still`):** un objeto invisible sin Step, Alarm, Draw ni raton cuyo
  paso de movimiento no cambia nada se salta hasta que algo escribe su posicion o su velocidad.
- **Teclas:** cada objeto guarda que grupos de teclas atiende (`key_words`); antes cada muro
  buscaba las flechas pulsadas por el evento de depuracion de la tecla V.
- **Nativo de obj_speartile_Step_0:** aparicion y esperas de las lanzas; el resto sigue en bytecode.

Comprobado: todas las variables de todas las instancias, frame a frame, iguales a la v72 en 211
salas (200 frames caminando) y en dos persecuciones; 112 combates; 6 hashes; ctest 8/8. Media de 26
salas: 15,2 -> 14,9 ms.

## v74

Omega Flowey, the lava rooms and the monsters' credits. Simulated times, 28 ms is the goal.

- Omega Flowey took 126 ms a frame at rest and up to 215 with bullets; now about 25 and 45-65.
  - His stalks are an animation of 62 pictures of 360x223, more than VRAM holds, so each frame read one
    and shrank it (25 ms, plus the SD read on a console). `dsi_gpu_restore` keeps the shrunk texels in
    RAM: at most 2 MB, only while 2 MB stay free, for sprites of 8 frames or more. They go on a room
    change and when RAM runs short, and their VRAM copies are the first to be evicted.
  - His body, pipes, knives, vine marks and bullets are natives (`battle_flowey_*`). The debug keys, the
    attack states of the eyes and random shaking stay in the bytecode.
  - The bullets of a saved file stay, unseen, until it is loaded: over 200 of them. `collides` rules out
    a turned, distant one before working out its corners, and `MaskWalk` compares turned masks in 16.16,
    going back to doubles next to a pixel edge, so the results do not change.
- `dsi_turn` (platform/dsi/turn.hpp) keeps the cosine and sine of the last angles: a turned sprite asked
  for them three times. A turned sprite off the canvas is dropped before that.
- Lava: `draw_sprite_part_grid` works out one position a column and one a row (room_fire5 34 to 27 ms).
- Credits: `battle_centered_text`, and text wholly above or below the view is not drawn. The lower
  screen no longer copies the monsters' names (31 to 12 ms).

## v75

Omega Flowey from the first soul to the end of the fight. Simulated times, averages of 100 frames.

- Every soul was tested (save key `[FFFFF] P`), with a test build whose heart keeps its HP, through his
  defeat and into room_flowey_endchoice. Phases went from 60-130 ms to 22-47; the end's cutscene is 41.
  Single frames over 100 ms remain where an attack's pictures are read for the first time.
- `game_end` starts the game again from its first room, silent: his laughter after a defeat went on for
  ever, its text growing (1700 ms a frame). `draw_text` skips the lines of a long text out of view.
- Deactivated instances no longer take part in collisions (44 ms with a file's bullets saved).
- Pictures kept in RAM (`KeptTexels`) are in VRAM's own format, big ones in at most 255 colours, and from
  3000 pixels up. The free heap is walked (10 ms and more) at most every 90 frames for them and every 20
  for the picture cache (`dsi_free_heap_recent`).
- Turned sprites go through whole numbers (`draw_sprite_dsi_turned`); `turned_mask_misses` rules out two
  turned masks by their axes; filled ellipses are drawn two game rows at a time.
- Natives: vines, flies, breath, shoes, gloves, flames, forks, teeth, television.

## v76

Asgore (battle groups 100 and 101) and Asriel (255 and 256). Simulated times, 3000 frames each, v75 -> v76:
averages 35.5 -> 29, 43 -> 35, 38.6 -> 33 and 27.7 -> 24 ms; the slowest tenth from 53-65 to 45-52. The helix of
Asgore's flames (250 of them) still goes over 60 ms and single frames of a first load over 100.

- Asriel's rainbow and the city behind his last form: the strips are noted down (`battle_raster_behind`) and
  composed a line at a time in fast memory, front first, two rows at once, and only the left half when the other
  mirrors it (`dsi_battle_mirror`).
- Bullets on the lower screen keep their opaque pixels at the size, tint and palette they are shown in
  (`DsiBattlePacked`), made the third time a picture is drawn alike.
- Bullets out of the lower window are left out before any sum (`drawn_out_of_window`), and whether a bullet is
  near the heart is asked in whole numbers (`nowhere_near_heart`).
- Lines (`battle_line_fixed`) in whole numbers.
- Natives: the flames from the sides, the purple glow, the falling stars and what they burst into; Asriel's
  last form also while no bullet is out.

## v77

- L and R no longer change the speed of the game (`speed_controls` is off on the DSi; `regml-speed.txt` still
  sets it).
- In a battle's menus L and R go to the previous and the next option (`dsi_battle_shoulders`): buttons, enemies,
  acts, items across both pages, mercy. They tap the game's own arrow keys, so its scripts play the sound and
  change the page; in attacks they do nothing. Outside battles L still brings the map back to the player.
- Checked in the simulator with the Spanish game: every menu, with 1, 5, 6 and 8 items, both ways.

## v78

The project is now ROLLY DSi, on its own: the ROM's title, the start and crash screens, `rolly-dsi.nds`,
`rolly-dsi.*pack` and `sd:/ROLLY`. The old names (`regml-dsi.*pack`, `sd:/reGML`) are used when the new ones are
not there (`src/dsi_names.hpp`), saves included. Inside, the code keeps the `regml` namespace, and the PC tool its name.

The heavy rooms of Hotland, the Core and the castle. Simulated times, average of a room, v77 -> v78:
barrier's corridor 95 -> 22 ms, Core's free battle 41 -> 13, spider shop 42 -> 26, walk and branch 42 -> 26, the
webs 32 -> 22, first lasers 31 -> 24, operatest 29 -> 19, fire6A 31 -> 22, mewmew2 21 -> 17. The sound test's room
162 -> 31. The sweep behind v76's figures had left Hotland out.

- `src/room_natives.inc`: natives for steam, springs, cogs, lava edges, lasers, strips of light, webs, puzzle
  tiles, belts, pipes, vents and the barrier, which leave out what the window does not show (`room_window`).
- A turned sprite's sine and cosine come from a table (`dsi_sine30`), and one out of the canvas whichever way it is
  turned is left out before that.
- `substr` runs natively: a script that walks a text took a copy of it a letter.
- Bosses: natives for Asriel, his lightning and stars, and Asgore's embers. Groups 100, 101, 255: 24.6 -> 24.2,
  34.6 -> 33.7, 31.0 -> 29.2 ms (2000 frames). What is left there is drawing hundreds of bullets.
- Still over 28 ms: Asgore's helix (over 60), Asriel's thickest attacks (45-55), Omega Flowey (20-47 by phase), and
  single frames of a first load.

## v79

- A page of text with options ran the text writer's bytecode every step for as long as the choice was up: the
  native writer left out the code that brings the options (`\C`). Toriel's "What is it?" 148 ms -> 13 ms a frame in the
  simulator (260 ms, 3.8 fps, on a console), and the same for every other question of the game. Asriel's endless
  ATK and DEF (`\z4`) had the same cause.
- That page also lost its last line, the options themselves, when they were two lines long: the lower screen took its
  letters for menu text. They now go where the dialogue's do.
- The last space of a choice no longer makes the text box a line taller.

## v80

- In a battle's attacks, a game more than 3 ms late leaves out a step's picture of the lower screen
  (`dsi_battle_skip`): bullets, box and heart move and hit as always, and the last picture stays. Never two steps running,
  and never while the game keeps up. `DsiVideoWindow::present` keeps the lateness (`dsi_frame_late`, up to 40 ms) and does
  not wait for the screen until it is made up. The upper screen is drawn every step.
- Simulated, 2000 frames, groups 101 and 255 run the same instructions with and without it. Leaving out every
  other picture, average 24.2 -> 22.5 ms (100), 33.7 -> 30.3 (101), 29.2 -> 24.2 (255), 25.6 -> 21.5 (256). Worked out from
  those, the slowest ten seconds go from 69 to 77 %, 73 to 81 %, 76 to 93 % and 90 to 99 % of full speed. The pacing
  itself (`present`) only runs on a console: not tested there yet.

## v81

- A picture that cannot be read no longer closes the game. When a read of the texpack failed, or there was no
  memory for it, the picture was decoded from data.win's PNG; that failed too and ended the game with "streamed
  texture PNG decode failed" (libpng gives the same error for both). Now the picture is left out and read again the
  next time it is drawn.
- `src/platform/dsi/sd_read.hpp`: a failed read from the SD opens the file again and goes on, up to three times, for
  data.win and the three packs. The texpack's header, read once at the start, is tried three times.
- Saves and `.ini` files are read whole, going on from the byte where a read failed. A stream took the failure for the
  end of the file: the game could load an empty save, send the player to the dog's room and write over file9. A save
  that cannot be read at all stops the game with a message; an `.ini` that cannot is not written over.
- Checked in the simulator with one read in three failing: pictures and loaded save equal to a run without failures.
  With every picture's read failing, the game goes on without them and they come back. With every read of every file
  failing (the card gone), it still stops.

## v82

- Text over a battle goes to the upper screen when a character is drawn where it would be below: Mad Dummy, Mettaton
  and others whose body is an object of its own are in the battle window, and the text box covered them. The box, its
  letters and size are the same; it is drawn by the 3D engine from 64 by 16 tiles, and typing uploads only the tiles
  that change. The speech bubble, empty since its text has a box of its own, is left out meanwhile. A text that starts
  above stays there until it ends.
- Bullets cut to the battle box (`draw_self_border`, some twenty kinds): their Draw runs natively from end to end, the
  borders are looked for once a frame, and a bullet's Step and Draw keep their variables' places apart instead of
  finding them by name again each time.
- A collision event without code (most bullets with the box's four sides) is skipped unless one of the two is solid.
  With a dozen or more sources and few targets the targets are listed once, not asked of the spatial grid per source.
- Native: the box's four sides at rest, `control_check`, `control_check_pressed`, obj_time's Post-Draw (every battle),
  and Mad Dummy's body.
- Simulator, Mad Dummy: 16.6 to 12.7 ms a frame on average, its fullest attack 28.4 to 19.5 ms, frames over 28 ms 84 to 9 in
  1,200 (what is left is loading pictures as an attack starts). Other battles 1 to 1.6 ms less a frame.
- 112 battles run with and without natives, 300 rooms and two chases against v81: same picture and variables.

## v83

- A variable's node is 32 bytes, a line of the DSi's cache, from slabs of 2 KB (`VariablePool`, `src/interpreter.hpp`):
  it was 48 with the heap's header, its value often across two lines. 30 to 100 KB more are free in the soak's rooms
  and battles, and there is less waiting for main RAM. On a PC only with `REGML_VARIABLE_POOL`, which the checks used.
- The draw list of a step that made or destroyed instances is dealt out by depth, not sorted from nothing.
- Hundreds of bullets of a kind: the battle's pictures, their scale's division, the text's portraits, the window
  test and the helix's sine are kept from one to the next. Faded turned pictures go through half of the columns.
- Simulator with its cache model, 40 steps of the thickest attacks, v82 -> v83: Asgore's helix 64.1 -> 50.3 ms, his
  fire rain 40.8 -> 37.6, Asriel's stars 40.1 -> 37.9, his final form 35.4 -> 34.5, Mad Dummy 20.4 -> 19.0, Mettaton
  26.6 -> 25.0. The first four are still over 28 ms.
- DSi captures of 19 battles against v82: every file the same. (These notes first claimed 112 battles, 300 rooms and two
  chases too. Those runs had used a v82 binary, as the test build with `REGML_VARIABLE_POOL` failed: see v84.)

## v84

- What an object costs just by being there. One without speed, gravity or path (`Instance::resting`), or that goes on
  at the same speed (`cruising`), no longer has its eight motion variables read and written each step; whatever writes
  one of them calls `motion_written`. `xprevious` and `yprevious` are copied only after a move.
- The rarer draw events (GUI, post...) visit a list of those that have them, not every object once per event. The
  collision pass reads each object once. Step and Draw keep the place of their code.
- A bullet remembers how far from its centre it can be touched (`Instance::reach`): far from the heart, only x and y
  are read.
- Simulator with its cache model, v83 -> v84: Asgore's helix 50.3 -> 45.8 ms, his fire rain 37.6 -> 35.7, Asriel's stars
  37.9 -> 37.2, his final form 34.5 -> 33.9, Mad Dummy 19.0 -> 18.5; Mettaton, with few objects, the same (25.0, 25.3).
- Against v82, so v83 is covered too: 112 battles, 300 rooms and two chases, same variables and picture, with
  `REGML_CHECK_RESTING` on (it reports a resting or cruising object whose motion changed: none). DSi captures of 19
  battles against v83: every file the same.

## v85

- `game_restart` and `game_end` start the game over as GameMaker does: persistent instances and saved rooms go, and the
  Game Start event comes again. They used to keep Undertale's `obj_time`, so the first room made a second one; both read
  the keys each frame and the second one cleared `global.control_pressed`. After losing to Omega Flowey the title screen
  ignored Z, X and C.
- The Game Over's text (typers 30, 32, 110 and others) has no right end (9999). The lower screen shrank its letters to
  fit that width, down to a dot. An end more than 640 units from the start no longer counts.
- The same end hid the text of Asgore's battle introduction, which is now on the lower screen.
- Checks: a real defeat and a `game_end` played in the simulator, back to a walking character; against v82, 112 battles,
  300 rooms and two chases with the same variables and picture; DSi captures of 18 battles as in v84 and Asgore's
  introduction with its text; no failure in three rooms' soak.

## v86

Perder contra Mad Dummy dejaba al jugador sin controles. La sala guardada conserva la alarma del
trigger del combate (la escena de después, `con=14`). El Game Over carga la partida desde esa sala,
la alarma salta en ese mismo fotograma y pone `global.interact = 1` después de que la carga lo haya
puesto a 0. El runner HTML5 de GameMaker procesa las alarmas igual y, por su orden de eventos, el
juego original haría lo mismo (no comprobado en el juego real).

Arreglo: cuando se ejecuta `scr_tempload` (solo lo llama `obj_gameover`), al cambiar de sala se deja
`global.interact = 0`. El bytecode sigue haciendo la carga.

Comprobado en PC y simulador, en inglés: la derrota contra Mad Dummy y una derrota normal vuelven a
poder moverse; 112/112 combates iguales a v82; 300/301 salas y 2 persecuciones iguales a v85
(`room_dogshrine` falla siempre); ctest 8/8 y 6 huellas; memoria igual que v85 en 3 salas. No
probado en una DSi real ni con el parche en español.

## Release v86

`tools/prepare-sd/` arma `RollyDS-v86.zip`: el motor, `regml` estático para Windows, Linux y macOS, y una ventana por
sistema que crea los packs en la SD. La de Windows se probó con Wine, la de Linux con diálogos simulados; la de macOS
no se ha ejecutado en una Mac. `interpreter.hpp` usa `std::unordered_map` donde no hay libstdc++ (macOS); el `.nds`
sale idéntico byte a byte. Imágenes del README en `docs/images/` (simulador, juego en inglés).
