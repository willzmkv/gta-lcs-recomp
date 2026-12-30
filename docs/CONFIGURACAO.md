# Configuração — `lcs.ini`

`lcs.ini` fica na raiz, ao lado de `lcs.exe`, e é lido/escrito tanto pelo `LCSLauncher.exe`
quanto pelo menu de configurações do jogo (F2). Código: `src/settings/settings.cpp`
e `settings_io.cpp`. Valores fora da faixa são limitados (`clamp`).

O `launcher.ini` guarda só as preferências do próprio launcher (`after_launch`, `theme`,
`reduce_motion`, …). `gtalcs/lcs.conf` e `gtalcs/controls.ini` são do jogo e **não** devem
ser sobrescritos.

## Tela

| Chave | Faixa | Significado |
|---|---|---|
| `display.window` | 0..1 | 0 = tela cheia sem bordas, 1 = janela |
| `display.fps` | 0..500 | Limite de FPS (0 = sem limite / V-Sync) |
| `display.vsync` | 0..1 | V-Sync |
| `display.timing` | 0..1 | 1 = o jogo segue o limite de FPS (padrão); 0 = ritmo original, 30 quadros por segundo |
| `display.cutscene_bars` | 0..1 | 1 = barras pretas nas cutscenes, como no PS2; 0 = sem barras, como no celular em tela larga (padrão) |
| `game.background` | 0..2 | Com outra janela em uso: 0 continua (padrão), 1 continua sem som, 2 pausa. Os vídeos só ficam sem som |
| `display.fps_counter` | 0..2 | Desligado, simples, detalhado |
| `display.renderer` | 0..1 | 0 = Direct3D 12, 1 = Vulkan. Lido ao abrir o jogo; se a API escolhida não iniciar, o jogo usa a outra. `LCS_RENDERER=d3d12` ou `vulkan` vale por cima. No Linux só existe Vulkan |
| `display.msaa` | 1, 2, 4, 8 | Antisserrilhamento da cena 3D (1 = desligado; padrão 4) |
| `display.scale` | 0..4 | Resolução interna: 0 = a da janela (padrão), N = N vezes a da janela em cada direção |
| `display.upscaler` | 0, 3, 4 | AMD FSR: 0 = desligado (padrão), 3 = FSR 3.1, 4 = FSR 4.1. Ligado, substitui `display.msaa` e `display.scale` |
| `display.upscale_quality` | 0..4 | AA nativo, Qualidade (padrão), Equilibrado, Desempenho, Ultradesempenho: a cidade é desenhada 1, 1,5, 1,7, 2 ou 3 vezes menor que a janela em cada direção |
| `display.upscale_sharpness` | 0..100 | Nitidez depois do FSR (padrão 80; 0 desliga) |
| `display.aspect` | 0, 169, 219, 43 | Proporção da imagem: automática, 16:9, 21:9, 4:3 |
| `display.hud` | 0..2 | Layout do HUD: esticado, 4:3 centralizado, widescreen (padrão) |
| `display.aniso` | 0..16 | Filtro anisotrópico das texturas com mips (0 = trilinear; padrão 16) |
| `display.skip_intro` | 0..1 | Pular vídeos de abertura |

## Gráficos

| Chave | Faixa | Significado |
|---|---|---|
| `graphics.ipad_shadows` | 0..1 | Sombras dinâmicas do iPad (o ajuste do próprio jogo, `m_PrefsDynamicShadows`) |
| `graphics.color_grading` (alias `graphics.post_process`) | 0..1 | Color grading Retina do iPad |
| `graphics.brightness` / `contrast` / `saturation` | 0..100 | Ajustes de imagem do mundo, dos modelos e da água, nos shaders do iPad (`tools/ipad_shaders.py`) |
| `graphics.exposure` | 0..200 | Luz da imagem pronta, com o HUD: 0 = metade, 100 = a do jogo (padrão, sem passe extra), 200 = o dobro |
| `graphics.texture_replacements` | 0..1 | Texturas dos mods (só elas; os outros arquivos do mod continuam valendo) |
| `ps2.pipeline` | 0..1 | Liga o pipeline de efeitos do PS2 |
| `ps2.timecycle` | 0..2 | 0 = iPad/Recomp, 1 = PS2 original, 2 = híbrido |
| `ps2.radiosity`, `ps2.color_filter`, `ps2.trails`, `ps2.speed_blur` | 0..1 | Efeitos individuais (`ps2.speed_blur` só funciona desde 2026-11-25: lia a velocidade do veículo no campo errado) |
| `camera.foot_mode`, `camera.vehicle_mode` | -1..3, -1..5 | Câmera escolhida com V a pé e em veículo. O jogo grava sozinho a cada troca e repõe depois de carregar um save; -1 (padrão) = a do próprio jogo |
| `camera.speed_fx` | 0..1 | Câmera de alta velocidade (padrão 1): FOV até +8,8° a 200 km/h e tremor estilo SpeedFX do SA só nas listras do blur lateral (de 100 km/h, máx. 1/636 da altura a 180; no passe do pipeline PS2) |

As teclas de teclado e mouse são editadas em Configurações → Controles (seções "Teclado & mouse")
e gravadas no perfil de controles `gtalcs/controls.ini` a cada troca.
| `ps2.*_intensity` | 0..200 | Intensidade (%) |

## Mundo (HD World e distâncias — ver [HD_WORLD.md](HD_WORLD.md))

| Chave | Faixa | Significado |
|---|---|---|
| `world.hd_radius` | 0..3 | 0 = original; 1..3 = células HD extras (3 ≈ 500 m) |
| `world.view_distance` | 0..100 | Far clip (até 3.200 m) |
| `world.detail_distance` | 0..100 | Distância de troca de LOD e de props |
| `world.population_distance` | 0..100 | Raio de spawn/remoção de peds e carros |
| `world.traffic_density` (alias `vehicle_density`) | 0..100 | Densidade de trânsito |
| `world.ped_density` (alias `pedestrian_density`) | 0..100 | Densidade de pedestres. O máximo depende da zona, pelo número de pedestres que o próprio jogo dá a ela em cada hora: inteiro em Chinatown, Red Light e na maior parte de Staunton; menor nas docas e em Portland View (`src/game/zone_population.h`) |
| `world.fps_target` | 0..240 | Meta de FPS (0 = desligado, padrão). Abaixo dela, reduz tráfego e pedestres até o piso e, mais devagar, a distância dos objetos (só volta depois de meio minuto com folga); a distância de visão não muda. Nunca passa do limite de FPS nem da tela; desligado no teste de desempenho |
| `world.streaming_memory` | 64..512 | MiB retidos pelo streaming |
| `fog.distance` | 10..100 | Fim da neblina (% do far clip base) |
| `fog.start` | 0..300 | Início da neblina (%) |

## Áudio, controles, legendas

| Chave | Faixa | Significado |
|---|---|---|
| `audio.volume`, `audio.music_volume` (alias `movie_volume`), `audio.sfx_volume` | 0..100 | Volumes. Música e efeitos usam o mixer do jogo (100% = 102 de 127, o padrão dele); o geral vale sobre a mixagem pronta |
| `audio.output` | 0..2 | 0 = estéreo, 1 = mono, 2 = lados trocados |
| `mouse.free_aim` | 0..1 | Mira livre com o mouse. No menu, "Mira livre" muda esta e `pad.free_aim` juntas |
| `mouse.sensitivity` | 10..400 | % |
| `mouse.invert_y` | 0..1 | Só o mouse; o controle tem `pad.invert_y` |
| `mouse.camera` | 0..1 | 0 = o mouse só mira e a câmera segue o personagem como no jogo original; 1 = o mouse gira a câmera (padrão) |
| `mouse.wheel` | 0..1 | 1 = a roda troca de arma e de rádio (padrão); 0 = só muda o zoom das miras telescópicas |
| `pad.preset` | 0..2 | Esquema do controle: 0 personalizado, 1 original do PS2, 2 moderno (padrão). Muda as quatro chaves abaixo; mudar uma delas o torna personalizado |
| `pad.trigger_drive` | 0..1 | 1 = R2/L2 aceleram e freiam; 0 = Cruz/Quadrado, e os gatilhos olham para os lados |
| `pad.trigger_shoot` | 0..1 | 1 = R2/L2 atiram e miram; 0 = Círculo/R1 |
| `pad.free_aim` | 0..1 | Mira livre no analógico direito. Sem a chave no arquivo, vale `mouse.free_aim` |
| `pad.aim_assist` | 0..1 | Com a mira livre: trava primeiro no alvo, e o analógico direito solta a mira (padrão 0) |
| `pad.deadzone_left`, `pad.deadzone_right` | 0..40 | Zona morta dos analógicos, % (padrão 14) |
| `pad.camera_speed` | 10..400 | Velocidade da câmera e da mira no analógico direito, % |
| `pad.invert_y` | 0..1 | Inverte o analógico direito. Sem a chave no arquivo, vale `mouse.invert_y` |
| `pad.vibration` | 0..200 | Toda a vibração do controle, %; 0 = nenhuma |
| `pad.ds_triggers`, `pad.ds_trigger_strength` | 0..1, 0..3 | Gatilhos adaptativos do DualSense: desligada, fraca, média, forte |
| `pad.ds_haptics` | 0..1 | O corpo do DualSense vibra com os efeitos do jogo, sem música nem rádio; sons contínuos (motores) entram com 1/5 da força |
| `pad.ds_haptics_strength` | 0..100 | Força dessa vibração, % (padrão 50). Substitui `pad.ds_haptics_gain_db`, que é ignorada |
| `pad.ds_police` | 0..1 | Barra de luz dinâmica do DualSense pisca em vermelho e azul com nível de procurado |
| `pad.ds_speaker` | 0..2 | Alto-falante do DualSense, por USB ou Bluetooth: 0 = mudo (padrão), 1 = todo o som; 2 = só a central da polícia. O que toca nele sai da saída normal |
| `enhance.prompts` | 1..4 | Ícones: auto, PlayStation, Xbox, teclado |
| `enhance.prompt_style` | 0..1 | 0 = ícones Kenney (padrão); 1 = Clássico, desenhados pelo port |
| `enhance.driveby_rate` | 0..1 | Tiro de dentro do veículo: 0 = ritmo do PS2 (múltiplos de 1/30 s: Uzi a cada 67 ms); 1 = cadência da própria arma (padrão; Uzi a cada 59 ms, no quadro seguinte) |
| `enhance.dismemberment` | 0..1 | 1 = cabeça, braço ou perna sai de quem morre por uma lâmina, uma explosão ou vários tiros no mesmo lugar, contando os dados no corpo caído: python e rifles de precisão 2, pistola 3, fuzis 4, submetralhadoras e metralhadoras 5, escopetas 8 chumbos (padrão); 0 = original, em que só a cabeça some |
| `enhance.executions` | 0..1 | Execuções do mod Ultra Violence. Por trás de alguém desprevenido, mirar nessa pessoa e atacar de perto faz uma execução; mirar por 2 s ou 5 s antes de atacar mostra as mais violentas. Sem mirar, o ataque é o normal. O mod não acompanha o jogo: no launcher, MODS, Baixar abre a página dele, e o launcher o instala quando o arquivo aparece em Downloads. Sem o mod, nada muda no jogo |
| `enhance.car_dents` | 0..1 | 1 = batidas, explosões, tiros e golpes amassam a lataria no lugar atingido; peças muito amassadas caem, e uma batida acima de 90 km/h pode estourar pneus. Em teste, desligado por padrão |
| `enhance.aim_walk` | 0..1 | 1 = com a mira livre, a pé e de pé, o personagem anda para todos os lados sem deixar de olhar para a mira. 0 = parado enquanto mira, como no jogo original |
| `enhance.aim_health` | 0..1 | 1 = seta sobre a cabeça de quem está na mira livre, de verde (vida cheia) a vermelha, até 100 m e só com a pessoa à vista |
| `enhance.subtitle_font` | 0..1 | Original / Oswald |
| `enhance.subtitle_outline`, `_size`, `_shadow`, `_background`, `_colour` | — | Estilo de legenda |
| `ui.font_scale` | 90..140 | Escala da fonte dos menus |
| `game.language` | 0..7 | EN, FR, DE, IT, ES, RU, JA, PT-BR. Em PT-BR os textos do jogo vêm de `assets/lang/portuguese.gxt`, se existir, ou do que acompanha o port, `launcher/assets/lang/portuguese.gxt` (tradução da comunidade "Tradução Definitiva GTA LCS Android", extraída com `tools/extract_ptbr_gxt.py`) |
| `mods.enabled` | 0..1 | Todos os arquivos de `modloader/` |
| `mods.<nome>` | 0..1 | Um mod só (`<nome>` = a pasta em minúsculas, com `_` no lugar do que não é letra ou número) |

## Câmera livre (F6)

`enhance.free_cam_speed` (25..400 %, 100 % = 20 m/s). F6 ou Trainer > Câmera liga e desliga. W/A/S/D movem, E ou
espaço sobe, Q desce, o mouse olha, Shift x4, Ctrl x0,25, Z/X afasta/aproxima; no controle: analógicos, gatilhos
(sobe/desce), A rápido, B lento, direcional cima/baixo zoom. O jogo continua e o personagem fica parado. É outra coisa a
câmera do mouse em volta do personagem e do veículo (`camera.vehicle_recenter`), que não mudou.

## FSR 3.1 e 4.1

A cidade é desenhada menor que a janela, com um deslocamento de menos de um pixel que muda a cada quadro, e a biblioteca da
AMD a reconstrói no tamanho da janela com os quadros anteriores. O visual de PS2, o HUD e os menus vêm depois, na resolução
da janela. Muda na hora, no jogo.

- Arquivos ao lado do jogo: no Windows, `amd_fidelityfx_loader_*.dll` e `amd_fidelityfx_upscaler_*.dll` (`dx12` e `vk`); no
  Linux, só `amd_fidelityfx_upscaler_vk.dll`, a mesma DLL do Windows, carregada pelo próprio jogo. A compilação baixa as DLLs assinadas da AMD e confere o SHA-256; `-DLCS_FSR_DLL_DIR=<pasta>` usa uma cópia local.
- Sem a DLL, ou numa placa que não oferece a versão pedida, o jogo usa o MSAA e a resolução interna, escreve o motivo no
  registro e o menu mostra `Indisponível`. O FSR 4.1 só aparece onde o driver o oferece.
- Vetores de movimento: `src/graphics/fsr/motion.h` e `scene_motion.h`. O chão e os prédios vêm da câmera e da profundidade;
  carros, pessoas e objetos são reconhecidos de um quadro para o outro e desenhados de novo com o movimento de cada um.
- Diagnóstico: `LCS_FSR_TRACE`, `LCS_FSR_VIEW` e `LCS_FSR_DEBUG`, em [DIAGNOSTICO.md](DIAGNOSTICO.md).

## Antisserrilhamento, resolução interna, proporção e HUD

As quatro valem na hora, no jogo, em Direct3D 12 e em Vulkan.

- `display.msaa` e `display.scale`: a cena 3D é desenhada num alvo próprio (janela x escala, N amostras) e reduzida para a
  janela antes do visual de PS2 e do HUD, que continuam na resolução da janela. Se a placa não tiver a contagem de
  amostras, o tamanho ou a memória, o jogo usa a combinação mais próxima que couber e escreve `Scene:` no registro. Com
  MSAA 1 e escala 0 a cena vai direto para a janela, como antes. Código: `src/graphics/scene_target.h`.
- `display.aspect`: a imagem do jogo fica com essa proporção, centralizada, com barras pretas no resto da janela.
- `display.hud`: 0 estica o layout 4:3 até as bordas (o radar fica oval), 1 mantém as proporções dentro de uma área 4:3 no
  meio, 2 mantém as proporções nas bordas da imagem (padrão). Mensagens grandes centralizadas não mudam. Código:
  `src/game/lcs_hud_layout.*`.

## Testes

`LCS_SET="chave=valor;chave=valor"` muda opções só naquela execução, por cima do `lcs.ini`.

## Chaves antigas

Das opções herdadas do launcher do Vice City Stories, só `memory.streaming` não é lida: lá ela conta MB da memória do PS2,
e aqui o mesmo papel é de `world.streaming_memory`. Ela é ignorada na leitura e apagada do `lcs.ini` na próxima gravação
(`obsolete()`, em `src/settings/settings_io.cpp`).
