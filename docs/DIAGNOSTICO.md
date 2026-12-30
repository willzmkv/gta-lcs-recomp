# Diagnóstico — variáveis de ambiente, rig de verificação e instrumentação

## 1. Variáveis de ambiente

Todas são lidas por `lcs.exe` (`src/core/main.cpp`, salvo indicação).

| Variável | Efeito |
|---|---|
| `LCS_HIDDEN_WINDOW=1` | Janela e swapchain criadas mas **nunca exibidas** (sem tela cheia, sem foco). Use sempre em testes automáticos: o usuário não pode ver a janela (`src/graphics/window.cpp`) |
| `LCS_TEX_WORKERS=N` | Threads do pipeline de texturas; `0` = decode síncrono antigo (A/B). Padrão: metade das threads de hardware, 2..8 (`src/graphics/texture_pipeline.h`) |
| `LCS_TEX_CACHE_MB=N` | Orçamento do cache de texturas decodificadas (padrão 256, `0` = desligado) |
| `LCS_MIPMAPS=0` | Sem cadeia de mips (A/B; padrão: mips nas texturas com filtro `*_MIPMAP_*`, `src/graphics/texture_pipeline.cpp`) |
| `LCS_FSR_TRACE=1` | A cada 120 quadros: quantas malhas podem se mover, quantas se moveram, a lente da câmera e os cortes |
| `LCS_FSR_VIEW=1` | Tela de depuração do FSR: vetores de movimento, profundidade e o que ele descartou |
| `LCS_FSR_DEBUG=1` | A biblioteca da AMD confere o que recebe e escreve os avisos; também mostra o carregamento da DLL no Linux |
| `LCS_CAMERA_BOOM=0` | A câmera original do jogo contra paredes (A/B) |
| `LCS_AIM_BLEND=0` | A troca seca original ao entrar e sair da mira livre (A/B) |
| `LCS_RADAR_SMOOTH=0` | O minimapa original, sem a suavização (A/B) |
| `LCS_WORLD_SEAMS=N` | Quanto as bordas abertas das peças do mundo avançam para fechar as costuras; `0` desliga (`src/game/mesh_borders.h`) |
| `LCS_DIAG_CAMERA="x,y,z,direção"` | Com `LCS_DIAG_CRUISE`: registra a câmera a pé em cada quadro; as variações estão em `src/game/lcs_camera_test.h` |
| `LCS_DIAG_LEFT_CAR=metros` | Sai do carro e se afasta até essa distância: motor, fumaça e despawn. Variações em `src/game/lcs_left_car_test.h` |
| `LCS_ANISO=n` | Sobrepõe `display.aniso` (0 = trilinear, 2/4/8/16) nas texturas com mips |
| `LCS_DIAG_WORLDDROP=1` | Detector do mundo sumindo em velocidade: `lcs_worlddrop.log` (desenhos do mundo e dos modelos, entidades visíveis, estado do descarte por campo de visão, zona PVS) e capturas `lcs_worlddrop_N.bmp` na raiz |
| `LCS_DIAG_F3=1` | Abre o painel F3 já na partida (capturas automáticas) |
| `LCS_DIAG_POPIN=1` | Com `CRUISE`: parado ao meio-dia em 3 pontos, 40 s cada, conta entidades novas por distância e visão (`[Popin]`, `src/game/lcs_popin_probe.*`) |
| `LCS_DIAG_POPIN_DRIVE=1` | A mesma contagem durante o trecho dirigindo do cruzeiro |
| `LCS_DIAG_WHD_DUMP=1` | Grava as listas das células do HD World em `scratch/whd_lists_N.csv` (analisar com `tools/whd_lists_analyze.py`) |
| `LCS_WHD_LQ_RULE=n` | Regra de substituição LQ: `1` (padrão) só a lista da célula atual do jogo tira o LQ que ela mesma troca por detalhe (não abre buraco que o jogo não tenha); `2` todas as listas desenhadas (abriu buracos na Red Light District); `0` desligada (A/B) |
| `LCS_WHD_FAR_DETAIL=1` | Volta a desenhar o detalhe pequeno e distante das células vizinhas (A/B da regra de 2026-12-29, `src/game/hd_world_far.h`) |
| `LCS_BENCH_SPOTS="x,y,z,direção;..."` | Com `LCS_BENCHMARK=1`, mede esses pontos (como o Ctrl+F3 os copia) em vez dos padrão e imprime `[BenchSpot]`: tempo do quadro, CPU da thread principal e GPU só deste processo (Linux), FPS, orçamento, carros, pedestres e draws. `LCS_BENCH_HOUR=h` escolhe a hora. `LCS_DIAG_FPS_TARGET=1` liga o `world.fps_target`, que o benchmark desliga |
| `LCS_DIAG_ZONE_POP=1` | Loga as densidades de carros e pedestres da zona quando mudam (`[ZonePop]`) |
| `LCS_WHD_SPHERE_SHIFT=1` | Volta a deslocar a esfera de corte dos registros vizinhos (A/B do defeito de 2026-12: a esfera já está em coordenadas do mundo, e movê-la tirava prédios da tela a cada troca de célula) |
| `LCS_DIAG_FLICKER=1` | Procura peças que somem e voltam dentro da tela: `[Flicker]` (peça, distância, quadros de ausência, causa, lugar na tela de -1 a 1), `[FlickerFrame]` (quadros que perderam 20 ou mais) e `[FlickerList]` (o que saiu da lista do HD World e por quê). Usar com `LCS_DIAG_DRIVE_FLY`. `pvs` = zona de visibilidade do próprio jogo, escondido por prédios; não é defeito |
| `LCS_DIAG_NO_PVS=1` | Ignora as zonas de visibilidade do jogo (A/B) |
| `LCS_DIAG_SHOTS="x,y,z,h;..."` | Com `CRUISE`: teletransporta, fixa a direção, grava `scratch/shot_N.bmp`, o dump `scratch/whd_shot_N.csv` (analisar com `scratch`/`tools`) e loga `[Shot]` (posição) e `[ShotVis]` (entidades visíveis a até 120 m) |
| `LCS_DIAG_SHOT_RADIUS=r` | Com `SHOTS`: raio do HD World nas capturas (padrão o do `lcs.ini`) |
| `LCS_PED_PUSH_FIX=0` | Desliga o empurrão ped → veículo independente de FPS (`CPhysical::ApplyCollision`: o fator de massa do ped contra veículo é **dividido** por `max(0,125; min(1; timestep·0,6))`) |
| `LCS_PED_MOUSE_CAM=0` | Mantém a mola de pitch e o giro automático do console na câmera a pé com mouse (`Process_FollowPed_SA`, hook 8b de `lcs_free_aim.cpp`) |
| `LCS_SHADOW_RES=n` | Resolução do shadow map das sombras dinâmicas do iPad (1024 = jogo, 2048, 4096 = padrão, 8192; `src/game/lcs_shadows.cpp`) |
| `LCS_DIAG_SAVEMENU=1` | Com `CRUISE`: dispara o pedido do menu de save (como o CD), loga o estado do frontend por quadro e navega só com ↓/↑/ESC — nunca confirma (não grava save) |
| `LCS_DIAG_MOUSECAM=1` | Com `CRUISE`: deltas de mouse sintéticos (pitch, depois yaw), solta e anda; loga Alpha/Beta da câmera (`[MouseCam]`) |
| `LCS_DIAG_PUSH=1` | Com `CRUISE`: Kuruma parado à frente, Toni corre contra ele 6 s; loga deslocamento do carro (`[Push]`, `[PushResult]`). `LCS_DIAG_PUSH_FPS=30` limita o FPS |
| `LCS_DIAG_SHOT_PITCH=a` | Com `SHOTS`: força o pitch (Alpha) da câmera antes da captura |
| `LCS_DIAG_SHOT_HOUR=h` | Com `SHOTS`: hora do jogo nas capturas (padrão 12) |
| `LCS_DIAG_SET="ps2_pipeline=0;color_grading=0"` | Com `SHOTS` (e `ps2_speed_blur=0` com `DRIVE`): pós-processamento só nesta execução — campos `ps2_pipeline`, `ps2_radiosity`, `ps2_color_filter`, `ps2_trails`, `ps2_timecycle`, `color_grading`. Nunca grava e não chama `apply_live` (que poderia mostrar a janela) |
| `LCS_DIAG_FONT=0\|1` | Com `SHOTS`: fonte do HUD/legendas nesta execução (0 = original, 1 = Oswald), nunca gravada |
| `LCS_DIAG_WANTED=n` | Com `SHOTS` ou `PADMAP`: põe n estrelas de procurado (checar layout do HUD) |
| `LCS_DIAG_LOAD_SLOT=n` | Com `VERIFY_HD`/`CRUISE`: carrega o slot n (0..8) em vez do mais recente. Só leitura |
| `LCS_DIAG_CAMMODE=1` | Com `LCS_DIAG_VERIFY=1`: vai direto da abertura ao teste do V, a pé e na moto, chama `CCamera::Init` e registra se os dois modos voltam (`[VerifyCamKept]`) |
| `LCS_DIAG_INTERIOR=1` | Com `CRUISE`: fica onde o save deixou o jogador (ex.: safehouse de St Mark's com o slot 0 do usuário), gira a câmera (`LCS_DIAG_INTERIOR_HEADING`, padrão 159,5) e captura `scratch/interior.bmp`; `LCS_DIAG_INTERIOR_RADIUS` = raio do HD World |
| `LCS_DIAG_PADMAP=1` | Com `CRUISE`: num Kuruma, passa máscaras de botões físicos por `InputSystem::remap_physical_pad` (como os drivers SDL3/XInput) e loga os campos do `CPad` de cada fase (`[PadMap]`) e quanto o carro andou (`[PadMapMove]`) |
| `LCS_DIAG_DRIVE=1` | Com `CRUISE`: Kuruma em Portland Blvd (norte), sem tráfego novo, acelera até `LCS_DIAG_DRIVE_BRAKE_AT` km/h (padrão 100; ou 230 m / 9 s) e freia até parar. Loga velocidade, FOV e modo da câmera no relógio do jogo (`[Drive]`, `[DriveResult]`) e captura `scratch/drive_fast.bmp` a 125 km/h. `_FPS=n` limita o FPS; `_TIMESCALE=0.25` faz o jogo dar passos de ~1/240 s (física de 240+ FPS que a janela oculta não alcança); `_MODEL=nome:id`; `_HOUR`, `_WEATHER` |
| `LCS_DIAG_DRIVE_BIKE=1` | Com `DRIVE` + `_MODEL=pcj600:205`: usa `CBike::Teleport`. O `[DriveResult]` traz `brake_swing_deg` (giro máximo de direção durante a frenagem) e `brake_lat_kmh` (maior velocidade lateral); termina se o piloto cair |
| `LCS_DIAG_DRIVE_STEER=x` | Com `DRIVE`: analógico esquerdo X segurado durante a frenagem (frear em curva) |
| `LCS_DIAG_DRIVE_SIDESHOT=beta` | Com `DRIVE`: fixa o Beta da câmera do carro antes de acelerar e captura `scratch/drive_side.bmp` (rodas de perto; use `--width 3840 --height 1620`) |
| `LCS_DIAG_DRIVE_FLY=v` | Com `DRIVE`: leva o carro em linha reta a `v` m/s, com a câmera de velocidade, para ver o mundo carregar e sumir. `_FLY_FROM=x,y,graus` escolhe a partida, `_FLY_Z=z` a altura, `_FLY_SECONDS=s` a duração, `_FLY_LOOP=m` volta a cada `m` metros, `_FLY_ROAD=n` segue as ruas do mapa a partir do ponto de partida (`n` escolhe o caminho). Capturas `scratch/fly_N.bmp`. Use uma tela 21:9 (`--width 3840 --height 1620`): o defeito de 24/12 não aparecia em 16:9 `[DriveFlyHitch]` loga cada quadro acima de 40 ms, e o `[DriveFlyResult]` traz o mais longo (`worst_ms`) |
| `LCS_DIAG_DRIVE_TRAFFIC=1` | Com `DRIVE`: mantém o tráfego e os pedestres |
| `LCS_DIAG_SHOT_SPAWN=nome:id` | Com `SHOTS`: cria um veículo na frente do jogador após o teletransporte |
| `LCS_DIAG_WRAP=1` | Loga cada mudança de modo de wrap de textura (`[TexWrap] gl= S= T=`); com `LCS_DIAG_TEXNAMES` o `[TexName]` traz o `gl=` para cruzar |
| `LCS_DIAG_HUDTIMER_KEY=gxt` | Com `HUDTIMER`: chave GXT do rótulo do relógio do rig (TIMER é uma frase longa; `LEVEL` = "Nível") |
| `LCS_DIAG_CFG_TAB=n`, `LCS_DIAG_CFG_DOWN=r` | Com `VERIFY_HD`: abre Configurações na sub-aba n, linha r, captura `scratch/verify_cfg_tab.bmp` e sai |
| `LCS_RAIN_30HZ=0` | Chuva por quadro como antes (padrão: `CWeather::AddRain` no tique de 30 Hz e chance de rastro escalada pelo timestep) |
| `LCS_STREAM_WAIT_FAST=0` | Volta a espera lenta da troca de ilha, do teletransporte e do load, e a segunda imagem da troca de ilha (A/B; `src/game/lcs_texture_loader.cpp`, PERFORMANCE.md §3.3) |
| `LCS_WHD_SWAP_FILTER=0` | Desliga o filtro de trocas de prédio do HD World (o exterior 936/2485 volta a cobrir a janela da safehouse) |
| `LCS_WHD_SWAP_LOG=1` | Loga cada reconstrução em que o filtro de trocas tira ids (`[WhdSwap] file= native= missing=`) |
| `LCS_SAVE_MENU=0` | O CD de save volta a abrir a tela antiga do frontend (padrão: menu global em SALVAR) |
| `LCS_SPEED_CAM=0` | Desliga o FOV de alta velocidade e o tremor de tela estilo SpeedFX do SA (`lcs_speed_cam.cpp`, `lcs_ps2_effects.cpp`) |
| `LCS_HUD_TIMERS=0` | Mantém os timers/contadores na posição do mobile (à esquerda do HUD) em vez de abaixo dele |
| `--width W --height H` | Argumentos do `lcs.exe`: tamanho da janela (útil no rig: `--width 3840 --height 1620` reproduz o 21:9 do usuário) |
| `LCS_LARGE_OBJ_FAR=0` | Desliga a regra de objetos grandes (raio de colisão ≥ 15 m desenhados até 30× o raio, máx. 1500 m; `src/game/lcs_distance.cpp`, `large_object_far`) |
| `LCS_SET="chave=valor;…"` | Opções do `lcs.ini` só nesta execução |
| `LCS_DIAG_BACKGROUND=a,b` | Finge que outra janela está em uso entre os segundos `a` e `b` (`game.background`) |
| `LCS_DIAG_CLONE=1` | Desenha o carro mais próximo outra vez, 4 m ao lado, em vermelho (`[Clone]`) |
| `LCS_DIAG_FIRE=1` | Loga cada tiro do jogador e o raio dele (`[Fire]`); com `LCS_DIAG_CROUCH=arma:f` (`:p`, em cliques curtos), atira andando: do quadril e mirando, em pé e agachado |
| `LCS_DIAG_FILM=quadro,quantos[,clima]` | Grava quadros seguidos em `scratch/film_<n>.bmp`, para ver o que pisca; o clima muda 400 quadros antes |
| `LCS_DIAG_FPS_TARGET=1` | Loga cada mudança do orçamento de `world.fps_target` (`[FpsTarget]`) |
| `LCS_DIAG_DRIVEBY=1` | Loga a hora de cada tiro dado de um veículo (`[DriveBy]`; `enhance.driveby_rate`) |
| `LCS_DIAG_GORE=arma:peça,…` | Um golpe mortal por vez, pelo `CPed::InflictDamage` do jogo, em pessoas postas na frente do jogador (`[Gore]`; `enhance.dismemberment`). Ex.: `26:2,17:0,10:0,12:0` = fuzil no braço esquerdo, pistola no peito, katana, granada. Peças: 0 peito, 2/3 braços, 4/5 pernas, 6 cabeça. Um terceiro número dá mais tiros no corpo caído (`17:3:3`). Fotos em `scratch/gore_*.bmp` |
| `LCS_DIAG_EXEC=arma:nível,…` | Uma execução por vez, com os botões de mirar e atacar do controle, diante de até quatro testemunhas, em pessoas postas na frente do jogador (`[Exec]`), com fotos em `scratch/exec_<caso>_<n>.bmp`. Ex.: `5:1,17:2,10:3` = faca, pistola, katana. Nível 0 ataca sem mirar: nada pode começar. Precisa do mod em `modloader/`. |
| `LCS_DIAG_EXEC_APART=metros:graus` | Com `LCS_DIAG_EXEC`: distância até a vítima (padrão 1) e quanto ela está virada para a direita. Junto a uma parede, `0.8:50` põe o atacante dentro dela se faltar a checagem de espaço |
| `LCS_DIAG_EXEC_COP=metros` | Com `LCS_DIAG_EXEC`: põe um policial a essa distância, virado para a cena (negativo: de costas), e escreve se ele viu. Os corpos no chão ficam em `scratch/exec_dead_<ms>.bmp` |
| `LCS_DIAG_CROUCH=arma` | Agacha, anda, vira, mira, atira, recua, rola, levanta pelo botão e correndo (`[Crouch]`), com fotos em `scratch/crouch_<n>.bmp`. `arma:m`: agacha e levanta andando, mira e solta a mira. `arma:a`: mira, atira, recarrega e baixa a arma, parado e andando (`:b`: andando para a câmera; `:s`: em pé). Estes três gravam `scratch/crouch.csv`, uma linha por quadro, e `tools/check_crouch.py` diz o que está errado (`--blade` para soco e lâmina) |
| `LCS_DIAG_CROUCH=arma:w` | De pé, mirando: anda para a frente, para trás, para os lados e na diagonal, atira andando, gira a roda do mouse mirando e depois de abaixar a arma. `arma:r`: já andando, mira, solta, recua, atira até recarregar |
| `LCS_DIAG_CROUCH=arma:t` | De costas para a mira, parado e depois correndo: mira, com uma foto a cada 30 ms. `:w`, `:r` e `:t` também gravam `scratch/crouch.csv`: `bones` abaixo de 1 é osso encolhido, `wring` é a torção (rad) entre quadril, coluna e peito |
| `LCS_DIAG_CROUCH_VIEW=graus` | Com `LCS_DIAG_CROUCH`: a câmera fica nesse ângulo em volta do jogador (0: atrás; 90: do lado) |
| `LCS_CROUCH_CAMERA=0` | Agachado, a câmera fica a do jogo |
| `LCS_DIAG_CROUCH=arma:z` | Mira, atira, anda, corre, pula, agacha e troca de arma ao acaso; `LCS_DIAG_SEED=<n>` repete a mesma sequência |
| `LCS_DIAG_AIM_STUCK=1` | Vira a mira sem parar e avisa (`[AimStuck]`) quando ela ou a câmera para de virar, ou quando a mira não sai ao soltar o botão |
| `LCS_DIAG_VEHICLE_SHOTS=driver<graus>` | Com `LCS_DIAG_CROUCH=arma:h`: põe um carro com motorista na frente, atira na cabeça e depois rouba o carro (`[VehicleShots]`, `scratch/shots_<n>.bmp`). `beside<graus>`: passageiro. `stock<graus>`: como era no jogo. `heli`: quatro estrelas e tiros no helicóptero. Com 28 a 30, mira pela luneta e atira de um em um. `helirocket`: um foguete a 5 m dele |
| `LCS_DIAG_AIM_HEALTH=1` | Com `LCS_DIAG_CROUCH=26:s`: põe uma pessoa na linha da mira com menos e menos vida, depois mais longe e atrás da parede (`[AimHealth]`, `scratch/health_<n>.bmp`). `hits`: fica a 8 m e loga cada acerto |
| `LCS_DIAG_TYRES=1` | Com `LCS_DIAG_CROUCH=arma:s` ou `:a`: põe a roda de um carro na linha de cada tiro e escreve a peça atingida (13 a 16: pneu) e o estado dos pneus antes e depois. `original`: sem a correção |
| `LCS_DIAG_TYRES=range` | Com `LCS_DIAG_CROUCH=26:s`: no primeiro tiro, traça a linha de 13 armas na horizontal, 80 m acima do chão, através de um carro e de uma pessoa a 5, 14, 25, 35, 42, 55, 70, 100, 140 e 190 m, com o alcance original e com o de um tiro de verdade (`[Range]`; X: atingiu). Termina com um tiro em primeira pessoa |
| `LCS_DIAG_TYRES=people` | A cada tiro, para cada pessoa em volta: distância, distância dos ossos, se uma linha no peito a atinge e se está na tela (`[People]`) |
| `LCS_DIAG_SPEAKER=1` | Finge que há um DualSense tocando e loga o pico, por segundo, do som que iria ao alto-falante dele (`pad.ds_speaker`) |
| `LCS_DIAG_HAPTICS=1` | Loga por segundo quanto o corpo do DualSense vibraria com os efeitos do jogo (`[Haptics]`, 1 = máximo), com ou sem controle |
| `LCS_DIAG_PAD=1` | Loga os bytes de cada efeito mandado aos gatilhos do DualSense (`[PadTriggers]` L2 \| R2) |
| `LCS_DIAG_POLICE_RADIO=n` | O jogador comete o crime `n` a cada 8 s; loga as frases da central da polícia e as grava em `scratch/police_radio.raw` (mono, 16 bits, 44100 Hz). Só há relatório com nível de procurado: usar com `LCS_DIAG_PADMAP=1 LCS_DIAG_WANTED=n` |
| `LCS_STOCHASTIC=0\|1\|2` | Sobrepõe `graphics.stochastic_textures` do `lcs.ini` (A/B): `0` desligado, `1` SkyGfx (mistura linear), `2` pesos aguçados (`w⁴`, mais contraste) |
| `LCS_DIAG_TEXNAMES=1` | Loga cada textura enviada uma vez (`[TexName] Textures_ETC_LOD/<txd>/<nome>.pvr`, com `stochastic` se está na lista branca; `src/game/lcs_stochastic.cpp`) |
| `LCS_SIREN_TAP_FIX=0` | Desliga a sirene/buzina por tempo (toque < 233 ms alterna a sirene, segurar toca a buzina; `src/game/lcs_physics_timing.cpp`) |
| `LCS_DIAG_SHOT_AREA=n` | Com `SHOTS`: força `CGame::currArea` nas capturas (o piso de interiores não carrega assim: inconclusivo para a safehouse) |
| `LCS_DIAG_SKIP=distance,memory,worldhd` | Não instala esses módulos (bissecção de bugs de render). Sem `memory` o mundo não carrega |
| `LCS_DIAG_CLOUDS=1` | Loga a cada 2 s as taxas de `CClouds::CloudRotation`/`IndividualRotation` e o valor esperado (independente de FPS) |
| `LCS_DIAG_HUDTIMER=1\|2\|3` | Com `SHOTS`: cria um relógio, um contador e um contador de barra (`COnscreenTimer::AddClock/AddCounter`) no 1º shot; `1` dispara as mensagens grandes estilos 0..6 (descobrir endereços), `2` deixa na captura o título de missão + mensagem de serviço (shot 0) e "missão cumprida" + "wasted" (shot 1), `3` mostra por captura um balão de ajuda (os dois últimos são os da câmera) sobre uma legenda |
| `LCS_DIAG_HUDTEXT=1` | Loga os textos do HUD (`[HudText]`: endereço de retorno, posição, fonte). Com o F3 aberto também grava `lcs_hudtext.log` ao lado do `lcs.exe` |
| `LCS_PED_INVIEW_MIN=m` | Piso da distância de spawn de pedestres na visão (padrão: sem piso — o jogo já usa ≥ ~90 m; 100–160 m esvaziou as calçadas perto do jogador) |
| `LCS_CAR_INVIEW_BASE=b`, `LCS_CAR_NODE_RADIUS=r` | Base do spawn de carros na visão (185) e raio de busca de nós (380) — 280/520 esvaziou as ruas |
| `LCS_DIAG_VERIFY=1` | Liga o rig automático: navega menus, tira capturas em `scratch/verify_*.bmp`, sai sozinho. Sem ela, `main.cpp:114` segue o fluxo normal |
| `LCS_DIAG_CRUISE=1` | Com `VERIFY`: inicia jogo, põe o jogador num Kuruma e percorre a rota de Portland com teletransportes; capturas `scratch/cruise_*.bmp`; termina com `[VerifyDone] Cruise complete. peak_ms= min_ms= cell_caps=` |
| `LCS_DIAG_CRUISE_FRAMES=N` | Duração da etapa de direção (padrão 620, mínimo 61) |
| `LCS_DIAG_AUDIT=1` | Ativa toda a instrumentação temporária `TMP_*` (seção 3) |
| `LCS_DIAG_BOOT_ONLY=1` | Com `VERIFY`: para após checar boot + ESC |
| `LCS_DIAG_VERIFY_HD=1` | Com `VERIFY`: captura a aba Gráficos & Mundo e segue para o teste HD |
| `LCS_DIAG_SUB_LANG=0..7` | Com `VERIFY`: novo jogo no idioma indicado para testar legendas/briefs |
| `LCS_DIAG_CUTSCENE=1` | Diagnóstico de cutscenes |
| `LCS_DIAG_NO_PS2=1` | Com cutscene: força `ps2.pipeline=0` |
| `LCS_DIAG_FPS=N` | Com cutscene: força limite de FPS |
| `LCS_DIAG_REVERT_PC=1` | Com cutscene: desfaz o patch de `CCutsceneObject::ProcessControl` |
| `LCS_DIAG_EARLY=1` | Com cutscene: despeja objetos da cena nos primeiros quadros de cada cutscene |
| `LCS_DIAG_NO_IPAD=1` | Desliga a camada `assets/ipad/` no LogicalFS (`src/vfs/logical_fs.cpp:187`) |
| `LCS_PHYSICS_TIMESTEP=0` | Desliga as correções de física em FPS alto (`src/game/lcs_physics_timing.cpp:82`) |
| `LCS_FOOT_WALL=0` | Desliga a correção da câmera a pé contra paredes (`src/game/lcs_free_aim.cpp:721`) |

Exemplo (PowerShell):

```powershell
$env:LCS_HIDDEN_WINDOW="1"; $env:LCS_DIAG_VERIFY="1"; $env:LCS_DIAG_CRUISE="1"; $env:LCS_DIAG_AUDIT="1"
.\lcs.exe *> scratch\audit_N.log
Remove-Item Env:LCS_HIDDEN_WINDOW, Env:LCS_DIAG_VERIFY, Env:LCS_DIAG_CRUISE, Env:LCS_DIAG_AUDIT
```

**Regras:** rode sempre com `LCS_HIDDEN_WINDOW=1` (o usuário não deve ver a janela). Não rode
enquanto o usuário estiver jogando. O rig injeta teclas só na própria janela
(`SendMessage`), nunca globalmente. O rig respeita o `lcs.ini` do usuário.

**Em jogo:** F3 abre o painel de diagnóstico (desempenho, HD World, posição, direção, armas, veículo, pools); Ctrl+F3 copia `x, y, z, direção` e grava `[F3]` no log.

### 1.1 `lcs.exe` no Linux, pelo Proton

Compila com o llvm-mingw (<https://github.com/mstorsjo/llvm-mingw>, testado com a 20261020) e roda no Proton, em D3D12
e em Vulkan. Compile num clone separado: o `lcs.exe` é copiado para a raiz do projeto.

```sh
export LLVM_MINGW=/caminho/do/llvm-mingw
cmake -S . -B build-win -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=tools/cross/llvm-mingw.cmake
ninja -C build-win lcs
LCS_RENDERER=d3d12 LCS_HIDDEN_WINDOW=1 LCS_BENCHMARK=1 tools/cross/lcs-proton.sh
```

- O rig `LCS_DIAG_VERIFY` carrega um save: sem nenhum em `gtalcs/userdata`, ele espera para sempre no menu.
- A primeira execução compila os shaders e engasga mais: para comparar, descarte-a.
- Um `timeout` encerra o Proton, mas não o `lcs.exe`. Confira se ele fechou antes de rodar de novo.
- Isto não testa o MSVC, que é o compilador dos jogadores, nem o driver de vídeo do Windows.

## 2. Tags úteis no log

| Tag | Origem | Conteúdo |
|---|---|---|
| `[Step N]` | `main.cpp` | Etapas de boot |
| `[THREAD] pthread_create` | `thread_manager.cpp` | Threads guest criadas |
| `[VerifyDone]` | `main.cpp:3218` | Fim do rig, com `peak_ms`/`min_ms` |
| `[Result] Render loop exited after N frames` | `main.cpp` | Totais de draws, shaders, texturas, buffers |
| `[LogicalFS] Session asset hits` | `main.cpp` | Quantos assets vieram de mods / iPad |
| `[D3D12] WARN: split_command_list_and_wait!` | `d3d12_backend.cpp:540` | Anel de upload cheio (stall de GPU) |

## 3. Instrumentação temporária ainda no código

Toda ela só imprime com `LCS_DIAG_AUDIT=1`, mas **deve ser removida antes de entregar**
(checagem: buscar `TMP_` e `LCS_DIAG_AUDIT` em `src/` deve dar zero).

| Tag | Arquivo:linha | Mede |
|---|---|---|
| `[TMP_D3D]` | `src/graphics/r_d3d12/d3d12_backend.cpp:398` (contadores), `:1918` (liga), `:4139` (imprime) | Tempo de quadro, guest, draw, texturas, splits |
| `[TMP_TEX_DECODE]` | `src/graphics/render_bridge.cpp:591-605`, `:1520`, `:1628` | Decode PVRTC/glTex e preparação D3D12 por quadro |
| `[TMP_PHASES]`, `[TMP_PHASES_SUB]`, `[TMP_PHASE_PROBE]` | `src/game/lcs_distance.cpp:994-1185` | Fases de `CGame::Process`, `RenderScene`, `RenderEffects`, streaming (stubs na página de hooks) |
| `[TMP_CAR_SPAWN]` | `src/game/lcs_distance.cpp:1145` | Distância de cada spawn aleatório |
| `[TMP_LOD_AUDIT]`, `[TMP_LOD_SUM]` | `src/game/lcs_distance.cpp:1636-1699` | LOD gêmeo visível sobre área HD |
| `[TMP_CAR_AUDIT]`, `[TMP_CAR_STUCK]` | `src/core/main.cpp:3115-3169` | Contagem de carros/nós e carros > 500 m |
| `[TMP_WHD]`, `[TMP_WHD_EVICT]` | `src/game/lcs_world_hd.cpp:1719`, `:2287-2366` | Custo do HD World por quadro e evicção |
| `[TMP_BUCKET]`, `[TMP_WORLD_FAST]`, `[TMP_MODEL_FAST]` | `src/game/lcs_batched_fast.cpp:1497-2013` | Custo do render nativo de lotes |

Também: a variável local `ev_scan_ms` em `lcs_world_hd.cpp` gera aviso C4189.

## 4. Como analisar um log

Percentis de tempo de quadro a partir das linhas `[TMP_D3D]`:

```python
import re, sys
w, g = [], []
for l in open(sys.argv[1], encoding="utf-8", errors="replace"):
    m = re.search(r"\[TMP_D3D\] f=\d+ draws=\d+ wall=([\d.]+) guest=([\d.]+)", l)
    if m: w.append(float(m[1])); g.append(float(m[2]))
p = lambda a, q: sorted(a)[int(q * (len(a) - 1))]
print(f"n={len(w)} wall p50={p(w,.5):.2f} p95={p(w,.95):.2f} p99={p(w,.99):.2f} max={max(w):.1f}")
print(f"guest p50={p(g,.5):.2f}  >33ms={sum(x>33 for x in w)}  >50ms={sum(x>50 for x in w)}")
```

Para ver de onde vem um pico: procure o `f=` do quadro lento e as linhas `[TMP_TEX_DECODE]`,
`[TMP_WHD]` e `[TMP_PHASES]` próximas (`pf=` é o contador do probe de fases, não o mesmo
número de `f=`).

## 5. Artefatos em `scratch/`

Gerados pela sessão anterior (2026-11-21..23). Os mais úteis:

| Arquivo | O que é |
|---|---|
| `audit3.log`, `audit4.log` | Últimas sondas completas (fases, texturas, D3D12, carros, LOD) |
| `spikes3.txt` | Picos extraídos do `audit3` |
| `diag_stages.log`, `diag_st.log` | Comparação GameTickThread ligada × thread única |
| `dis_step1.txt`, `dis_step1b.txt` | Disassembly de streaming, `ScanWorld`, `RenderVehicles`, `CanBeDeleted`, `LoadAllRequestedModels` |
| `dis_hot4.txt` | `RenderEffects`, `CStreaming::Update`, `RemoveDistantCars`, `cRelocatableChunk::Fixup` |
| `dis_matt_pvr.txt` | `MattRenderScene`, `uploadPVRTexture`, `CWorld::Process`, `cWorldStream::LoadLevel` |
| `dis_elem_cb.txt`, `dis_skin_lgl.txt` | `ElementDefaultRenderCallBack` (skinning), `lglTextureManager`, `RslQuat*`, `StreamThread` |
| `dis_cgame_lgl.txt` | `CGame::Process`, `RenderScene`, `lglTextureLoader` |
| `relocs.txt` | Todas as relocações do `libGame.so` (3 MB) |
| `cruise_*.bmp/png` | Capturas do rig (bank/china/stmarks com hd0 vs hd3, células 0..5) |

Disassembly: `llvm-objdump` do ROCm (`C:\Program Files\AMD\ROCm\7.1\bin\llvm-objdump.exe`)
não reconhece aarch64 por padrão — é preciso passar `--triple=aarch64-linux-android`. O
`libGame.so` fica em `gtalcs\gamefiles\android-libs\libGame.so` (junction, somente leitura).

## 6. Histórico das sessões de agentes

As transcrições das sessões anteriores (Antigravity/Gemini) ficam em
`C:\Users\dejot\.gemini\antigravity-cli\brain\<id>\.system_generated\logs\transcript_full.jsonl`
(um JSON por linha com `type`, `created_at`, `content`). Sessões deste projeto:

| ID | Período | Tema |
|---|---|---|
| `eacd28dd-…` | 11-20 19:49 → 11-22 16:52 | Launcher, menu global/principal, prompts, legendas, crashes HD World |
| `89aca45b-…` | 11-21 02:31 → 11-21 11:55 | Prompts para outros agentes, efeitos PS2, upscale de artworks |
| `088c687b-…` | 11-22 17:27 → 11-23 14:48 | Pop-in, população, performance, stutters (parou sem concluir) |

Os resumos de *checkpoint* (`type == "CHECKPOINT"`) trazem o estado completo a cada
compactação; o último está no passo 5174.
