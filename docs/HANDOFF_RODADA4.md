# Handoff — rodada 4 de feedback (2026-11-25, tarde)

Continuação de [HANDOFF.md](HANDOFF.md) (leia as regras de isolamento de lá primeiro). Este arquivo
registra o trabalho em andamento quando a sessão parou: o que está no working tree sem commit, o
que foi descoberto por análise estática e o que falta fazer.

## 0. Regras do momento

- Builds liberados de novo pelo usuário em 2026-12-01. Antes de qualquer build, confira que não há
  `lcs.exe` aberto (o deploy falha e você atrapalha o teste dele). Nunca mate processos dele.
- Testes do rig sempre com `LCS_HIDDEN_WINDOW=1` (a janela nunca pode aparecer).
- Commits locais autorizados, etapa por etapa (inglês, terminando com
  `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`). **Push não autorizado** — perguntar.
- Último build deployado = commit `33bb616` (2026-12-01). O zoom das miras pela roda do mouse
  (commit `4ed55b7`) continua **sem teste no rig**.

## 1. Ícones das telas de ajuda — commit `68b3e8d`, verificado no rig

Ícones das telas de ajuda. A caixa de ajuda do táxi mostrava um mouse com o botão direito: os
textos do GXT pt-BR usam tokens `::BTNL1::`, `::BTNR1::`… desenhados pelo nosso overlay, e
`BTNL1` estava fixo em RMB (agrupado com LOCKON).

| Arquivo | Mudança |
|---|---|
| `src/ui/imgui_overlay.cpp` | `promptKeyForToken()` + `kbPromptKey()` substituem a lambda `normalize_gxt_token`: o token vira tecla/botão conforme contexto (a pé / veículo / menu via `PCControls`), layout moderno ou clássico (`InputSystem::classic_ps2_triggers`) e as teclas configuradas pelo usuário |
| `src/ui/ui_assets.h` | declara `promptKeyForToken` (+ `#include <string>`) |
| `src/ui/global_menu.h/.cpp` | `ui::keyDisplayName(vk)` (expõe `vkDisplayName`) para teclas sem PNG |
| `src/game/lcs_subtitles.cpp` | `token_fallback_label` agora usa o mesmo resolvedor e devolve `std::string` (3 chamadas com `.c_str()`) |
| `src/game/lcs_prompts.cpp` | caminho por sprite: `_L1` no teclado em veículo → buzina; pad moderno em veículo → `l3` (spec nova desenhada como "L3") |

Mapeamento principal (teclado / pad):

- `BTNL1`, `SUBMISSIONS`, `PHONE`, `BUY`, `SWAP` (L1 = ação/sub-missão): veículo → buzina (H) /
  L3 no layout moderno; a pé → `sub_mission` (TAB) / L1.
- `BTNR1`, `PILL`: veículo → freio de mão (Espaço / R1); a pé → mira (RMB / L2 moderno).
  `LOCKON*`, `SHOOTCAM` → mira.
- `BTNA`: menu → Enter; veículo → W (R2 moderno); a pé → Shift. `BTNX`: veículo → S (L2
  moderno); a pé → Espaço. `BTNB`/`FIRE`/`EXPLOSION`… → LMB (R2 moderno a pé).
- `BTNDUP`/`BTNDDOWN`: a pé → roda do mouse (zoom/câmera); `BTNDDOWN` em veículo → buzina.
  `BTNDLEFT`/`BTNDRIGHT`: a pé → Q/E (armas); veículo → R (rádio) / L1 moderno.
- `LOOKBEHIND`, `BTNR3`, `L3`, `CROUCH` → C. `HORN`/`SIREN` → H (L3 no pad).

Como testar: entrar num táxi → caixa "As missões de Taxista … pressionando [H]". Conferir também
com controle (layout moderno deve mostrar L3; clássico, L1).

## 2. Ferramentas novas: `tools/scm/` (decompilação do main.scm)

- `extract_main_scm.py` → `scratch/scm/main.scm` (lê o `data_main.wad` do usuário; o arquivo é
  asset do jogo, fica em `scratch/`, que é ignorado pelo git).
- `optable.py` (precisa `capstone`) → `scratch/scm/optable.json`: formato dos argumentos de cada
  opcode, extraído dos `CRunningScript::ProcessCommandsXToY` do `libGame.so`.
- `scmdis.py` (disassembler linear; `HELPER` = contagens dos comandos Locate*/InArea*) e
  `dismission.py <n>` → `scratch/scm/m<n>.txt` (alvos negativos de GOTO já convertidos).
- `lcs_elf.py`: símbolos/PLT/disassembly do `libGame.so` (base das outras).

Formato do main.scm Android (para quem continuar):

- No WAD: entrada em `0xb1e0787`, 1.348.488 bytes. WAD inteiro em XOR `0x66AF66AF` com fase = offset
  absoluto & 3; algumas entradas são zlib.
- Script space = arquivo + 8 (cabeçalho: tamanho do main `0x42f6a`, maior missão `0x5c40`).
  118 missões, tabela de offsets em script `0x6490` (missão 10 = táxi `TAXIDR`).
- Opcode de 2 bytes: bits 0–14 = número, bit 15 = NOT. Parâmetros tipados: 0 fim; 1 int 0;
  2 float 0; 3/4/5 float com 1/2/3 bytes altos; 6 int32; 7 int8; 8 int16; 9 float32; `0x0a/0x0b`
  TIMERA/B; `0x0c–0x6b` locais; `0x6c–0xcb` array local (+2 bytes); `0xcc–0xe5` globais
  (`(t-0xcc)*256 + byte`); `≥0xe6` array global (+3 bytes). Texto = 8 bytes inline. GOTO com alvo
  negativo = relativo ao início da missão.
- Opcodes já identificados: `0x01` WAIT, `0x02` GOTO, `0x4d` GOTO_IF_FALSE, `0xdb` ANDOR, `0x50`
  GOSUB, `0x51` RETURN, `0x5ae` GOSUB com parâmetros (int8 n, 1 byte, int8 shift, alvo, n valores),
  `0x5ab` GET_PAD_STATE (chave → var), `0x572` DOES_CHAR_EXIST, `0x11d` IS_CHAR_DEAD, `0x2e2`
  GET_RANDOM_CHAR_IN_ZONE, `0x1c2` GET_GAME_TIMER, `0x3c8` timer na tela, `0x3c9` contador na tela,
  `0x0bc` PRINT_NOW, `0x3da` CLEAR_THIS_PRINT, `0x3ea` PRINT_HELP, `0x3eb` CLEAR_HELP, `0x3a9`
  SCRIPT_NAME.
- `GET_PAD_STATE` chaves: 0 = `CPad::GetOddJobTrigger` (L1 just-down; chama
  `Touchscreen::SetMissionAvailable`), 12 = GetHorn, 13 = HornJustDown. **O script nunca lê 12/13.**

## 3. Achados da rodada 4

### 3.1 Pisca do texto e do minimapa ao iniciar o táxi — corrigido (commit `29e1a53`)

Vídeo do usuário: `H:\Gravações OBS\2026-11-25 11-36-12.mp4` (4K, 60 fps; PyAV instalado). Quadro a
quadro, o texto "Procure um passageiro." e um blip na borda do radar alternam a cada frame, sempre
um sem o outro, e o blip alterna entre duas posições.

Lógica da missão `TAXIDR` (script `0x4c0bb–0x4e26c`):

1. Busca (loop `0x4c219`, WAIT 0): `GET_RANDOM_CHAR_IN_ZONE "IND_ZON"/"COM_ZON"/"SUB_ZON"` → L0.
   Aceito → ADD_BLIP + `PRINT_NOW "TAXI1"`.
2. Loop do candidato (`0x4c37a`): `NOT 0x102 G537, L0, 70.0, 70.0, 20.0, 0` (jogador fora de uma
   caixa 70 × 70 × 20 m do ped) → GOSUB `0x4d034` (CLEAR_THIS_PRINT TAXI1, REMOVE_BLIP, libera o
   ped) → volta à busca.
3. O handler do `0x2e2` (`libGame` `0x3ebf70`) percorre o pool de peds do fim para o começo e
   devolve o **primeiro** ped válido na zona com z ±5 m do jogador, pulando só o último devolvido
   (global no GOT `0x7fb300`). Não há limite de distância.
4. O port amplia a população (`src/game/lcs_distance.cpp`, ~linha 1431: `PopulationCullRange`
   mínimo 140 m, até 340 m; `MaxPeds` ×1,4): existem peds a mais de 70 m, a busca escolhe um ped
   distante, o loop o descarta no frame seguinte, a busca escolhe outro… Não é FPS: é a distância
   de população. (O texto aparecer no frame "sem blip" é provavelmente o overlay de legendas
   desenhando com 1 frame de atraso.)

Só a missão do táxi usa `0x2e2` (3 ocorrências, todas em `TAXIDR`), então dá para restringi-lo sem
efeito colateral. **Corrigido em 2026-12-01** (bloco 13 de `LcsDistance::install`). Rig
`LCS_DIAG_DRIVE_TAXI` (táxi parado na Portland Blvd, Tab inicia a missão, conta trocas do último ped
devolvido em 8 s): 183 sem a correção (`LCS_TAXI_FARE_FIX=0`), 0 com ela, 185 com
`LCS_TAXI_FARE_RADIUS=150` ou ilimitado. Desenho:

- Detour de 16 bytes em `0x3ec1a0` (início do caminho de aceite do `0x2e2`, logo após a checagem de
  z). Palavras originais a conferir antes de aplicar: `ldr x8, [x27]`; `mov x11, #0xb587`;
  `movk x11, #0x586f, lsl #16`; `movk x11, #0x86fb, lsl #32`.
- Stub: salva q0–q2 na pilha (`stp q0, q1, [sp, #-48]!` + `str q2, [sp, #32]`), calcula
  dx² + dy² com o ped em `[x29-0x70]`/`[x29-0x6c]` e o jogador em `[x29-0x60]`/`[x29-0x5c]`,
  compara com R² (R = 60 m, abaixo dos 70 m da missão), restaura; se longe → `b 0x3ec0d4`
  (rejeita: w8 = -1 e x11 já estão carregados nesse ponto); se perto → executa as 4 instruções
  substituídas e volta para `0x3ec1b0`.
- Teste: entrar num táxi com a população padrão e no máximo, ativar a missão e conferir que o blip
  e o texto ficam estáveis; se não houver ped a menos de 60 m, o jogo mostra "TAXI1A" ("Não há
  nenhum passageiro por aqui…") a cada segundo, como no original.

### 3.1b Passageiro do táxi que nunca embarca — corrigido (commit `5b3ac10`)

- Vídeo do usuário de 2026-12-01: a seta azul marcava um ped em outro nível (praça elevada, rua de
  baixo). A busca aceita ±5 m de altura, mas o embarque exige táxi parado a 7 × 7 × 2 m. O filtro do
  `0x2e2` agora também rejeita peds a mais de 1,5 m de altura do jogador (`LCS_TAXI_FARE_HEIGHT`).
- Rig `LCS_DIAG_DRIVE_TAXI_PICK=1|2`: táxi parado passa em `IsVehicleStopped` 100% dos frames a 120
  fps (também no meio-fio do usuário, 1042,1,-361,9); passageiro posto ao lado embarca em ~3 s.

### 3.2 "As missões só ativam com 3 toques na buzina" — não reproduzido

- Rig (`LCS_DIAG_DRIVE_TAXI=72`): **um** toque de 300 ms em H iniciou a missão (`G561 = 1`).
  Falta o usuário confirmar no build novo.

- Lançador `TAXIM` (script `0x1df92`): em loop WAIT 0, se o jogador dirige um táxi (modelos 151,
  166, 181), sem missão (G561 = 0, G2005 = 0), mostra a ajuda uma vez por 5 s e lê
  `GET_PAD_STATE 0` (L1 just-down); se apertado, espera soltar e lança a missão 10.
- No PC a buzina já levanta L1 (`pc_controls.cpp`: `horn → (1u << 9) | (1u << 6)` em veículo; no
  pad, L3 → D-pad baixo + L1 em `input_system.cpp`). Pelo script, **um toque deveria bastar**.
- Cancelar (GOSUB `0x4d05f`): 1º L1 mostra "CAN_CON" por 2,5 s; 2º L1 nesse prazo cancela.
- Próximo passo: teste no rig segurando H dentro de um táxi, logando por frame `CPad` L1 NewState
  (`+0x0a`) / OldState (`+0x3e`) e o retorno de `GetOddJobTrigger`, para ver se o just-down chega
  ao script. A frase do usuário é ambígua ("funcionamento esperado original"); confirme com ele o
  que espera antes de mudar comportamento.

### 3.3 "Timer das missões acaba rápido demais" — sem dependência de FPS encontrada

- `COnscreenTimerEntry::Process` (`0x3caac4`) desconta `fcvtzu(ms_fTimeStep / 50 * 1000)` por frame:
  em FPS alto fica levemente **mais lento** (truncamento), não mais rápido. É chamado uma vez por
  `CGame::Process` (via `CUserDisplay::Process`). O `CTimer::Update` HLE (`main.cpp` ~1205) é tempo
  real; o script também roda uma vez por frame (sem limite de 30 Hz).
- Táxi: tempo = 90 ms por metro da rota (fixo), teto de 150 s / 240 s, +10 s na primeira corrida.
  Gorjeta "TIP": cai 4 por segundo (`GET_GAME_TIMER`, tempo real) e perde 20 % a cada dano no carro
  (mais de 50 de saúde desde a última penalidade).
- Hipóteses: (a) o usuário chama a gorjeta de timer e o dano de colisão por frame é maior em FPS
  alto; (b) bombeiro/ambulância/vigilante têm lógica por frame (ainda não decodificadas — nomes das
  missões pela 1ª instrução `SCRIPT_NAME`). Medir no rig: timer na tela × relógio real a 144 fps.

## 4. Outras pendências da semana

- Moto: frear em curva gira ~3× mais em FPS alto (em reta está ok).
- **Rodas (corrigido 2026-12-01, commits `c25b766`, `c22f3c6`)**: tudo em tempo de carga/desenho, sem
  arquivos: (1) `tyres.pvr` é 4 tiras de w/4 colunas (cada malha mapeia uma tira por polígono, da
  ponta direita à esquerda) → colunas das pontas viram a média e degradê; faixas de linhas suavizadas
  (`LCS_TYRE_SMOOTH=0` desliga); (2) malhas de pneu/calota subdivididas ao redor do eixo x até 64
  lados (`LCS_WHEEL_ROUND=0|1|2`), anexadas à cópia em CPU dos buffers do jogo. Hook de upload agora
  tem pré-chamada (`RenderBridge::set_upload_filter`). Diagnósticos: `LCS_DIAG_TYRE_MESH`,
  `LCS_DIAG_TEXDUMP_ID`, `LCS_DIAG_DRIVE_SIDESHOT=beta,alpha` + `_SIDESHOT_V`.
- Gotas de chuva na tela ausentes.
- **Mundo sumindo ao acelerar em alta velocidade** — **corrigido em 2026-12-24**, ver a linha 24 da
  tabela do `HANDOFF.md` (relatado de novo em 2026-12-01). Screenshot do
  usuário de 2026-11-25 07:38 (05:30, chuva, 96 fps, 3840×1620): chão, calçada, peds, carros, postes
  e objetos pequenos visíveis; **prédios ausentes**; o carro do jogador aparece "fantasma" na metade
  de baixo. Por que os testes antigos não reproduziam: os estágios do rig VERIFY desligam o HD World
  (`set_radius(0)`) e usam distância 85 — o usuário usa `hd_radius=3`, distâncias 100.
  `LCS_DIAG_DRIVE_FLY` restaura isso: 216 e 288 km/h, dia/noite/chuva, a 40 m e na altura da rua,
  sem queda de draws. **Detector no jogo** (sempre ligado): queda brusca de draws grava
  `lcs_worlddrop.log` (posição, câmera, FOV, hora, clima, velocidade, estado do HD) +
  `lcs_worlddrop_N.bmp` na raiz. Pedir ao usuário para reproduzir e mandar esses arquivos.
  Suspeita ainda em aberto: HD World (`lcs_world_hd.cpp`, ~linha 2071) marca a célula nativa atual
  como coberta mesmo sem HD pronto quando há `native_chunk`.
- Tabela exata do SpeedFX do SA (o exe da Steam não tem símbolos).
- Registrar as rodadas 3 e 4 em `HANDOFF.md` / `DIAGNOSTICO.md`.
- Perguntar ao usuário sobre push.

## 5. Ordem sugerida

1. Analisar `lcs_worlddrop.log`/`.bmp` quando o usuário reproduzir o mundo sumindo.
2. Testar o zoom da sniper pela roda (sonda nova: dar sniper, mirar, rolar, medir FOV).
3. Medir timer/gorjeta (3.3) e decodificar as outras missões de veículo.
4. Build LTO, atualizar os docs, perguntar sobre push.

## 6. Pendências do feedback de 2026-12-01 10:57 (não iniciadas)

Arquivos do usuário: vídeo `H:\Gravações OBS6-12-01 10-54-28.mp4`; prints `Screenshot 2026-12-01
105339/105515/105600/105638/105654/105709.png` (pasta Screenshots).

1. **Dirigibilidade em FPS alto (prioridade)**: ao virar em qualquer velocidade os pneus soltam fumaça
   (derrapagem), a direção fica "dura", frear/virar/freio de mão demoram mais e o carro arrasta (~74 fps).
   Plano: no rig DRIVE (`main.cpp` ~3824, estado 1 → 2) criar `LCS_DIAG_DRIVE_TURN=x`: ao chegar em
   `_BRAKE_AT`, segurar o volante x com acelerador por 3 s e logar giro (graus/s), raio, perda de
   velocidade e estado das rodas; comparar `_FPS=30` × padrão × `_TIMESCALE=0.25`. Suspeitos: correções
   de `lcs_physics_timing.cpp` (aderência lateral/freio, "braking lateral-grip hooks") e termos por
   frame em `CVehicle::ProcessWheel` / `CAutomobile::ProcessControl`.
2. **Rodas de moto continuam poligonais**: o arredondamento só pega texturas `tyres` e `wheel_*_q`; as
   motos usam texturas próprias. Achar os nomes (`LCS_DIAG_TEXNAMES`) e a estrutura da malha
   (`LCS_DIAG_TYRE_MESH`; eixo pode não ser x).
3. **Linhas de repetição em rodas de caminhão/Hummer (Patriot, modelo 137)**: as malhas usam outras
   faixas de u (levantamento: vbo 141 u 36..95, vbo 155 u 66..124 → cruzam a divisa das tiras de 16 px),
   então o "platô por tira" não serve para elas. Solução robusta: textura derivada por malha (ids GL
   sintéticos via `upload_d3d12_texture_rgba8`), com platô/degradê nas colunas exatas de início/fim de
   cada segmento (u × `vc_ins_vec4_texture_params.x` / 255) e trocar a textura ligada no desenho.
4. **Scope da sniper com linhas de repetição** (print 105709): investigar as texturas/sprites do scope.
5. **Pausa durante cutscene**: a tela de pausa abre, mas o áudio da cutscene continua; ao sair da pausa
   os modelos ficam travados enquanto o áudio segue, até pular a cutscene. (Relato de 2026-12-01.)

## 7. Depois de todas as correções: menu estilo GTA VI

Pedido do usuário: voltar ao menu (ImGui global menu) e deixá-lo mais parecido com o do GTA VI, usando
cores e assets reais do LCS, com a skill `impeccable` para as decisões de design. Referências em alta
qualidade: `C:/Users/dejot/Pictures/Screenshots/Screenshot 2026-11-23 155825.png` até `160059.png`
(14 prints: 155825, 155834, 155853, 155859, 155903, 155907, 155910, 155915, 155933, 160022, 160040,
160045, 160051, 160059).

## 8. Status em 2026-12-01 (tarde)

Feito (commits locais, sem push):

- **Dirigibilidade em FPS alto** (`lcs_physics_timing.cpp`, chaves `LCS_PHYS_*=0` para A/B):
  - `LCS_PHYS_TURN_DAMP`: amortecimento de giro `×0,99` por frame (inline em `CPhysical::ProcessControl`
    +0x348fac e em `ApplyAirResistance` +0x348bf8) virou `0,99^min(1, ts/1,667)`. Era 0,30/s a 120 fps
    contra 0,74/s a 30 fps.
  - `LCS_PHYS_STEER`: rampa do volante/inclinação (`ProcessControlInputs` de carro e moto) com o fator
    exato da curva de 30 fps.
  - `LCS_PHYS_LATERAL`: aderência lateral em `ProcessWheel` (+0x4f755c) escalada por ts/1,667.
  - `LCS_PHYS_TYRE_SMOKE`: fumaça de pneu (partícula 0x42) com chance ts/1,667 por frame.
  - Rig: `LCS_DIAG_DRIVE_TURN=x` (+`_MS`, `_HB` freio de mão). Curva cheia 0,8 s a 25 km/h: 40,5° → 44,5°
    a 120 fps (30 fps: 45,8°). A 50 km/h ~4% de diferença; freio de mão ~10% (meio frame de Euler).
- **Pausa na cutscene**: o menu agora pausa os streams (`cSampleManager::PauseAllStreams`) quando há
  cutscene. Rig `LCS_DIAG_CUT_PAUSE=<s>`.
- **Rodas de moto arredondadas** (kind 3 = texturas da pasta da moto; detecção geométrica, escala por
  eixo, grade angular, diagonal geométrica para malhas dupla face). PCJ, Faggio e Sanchez conferidas.
- **Calotas sem riscos** (`hubcap_texture_for_draw`: cópia da textura com as bordas do setor suavizadas,
  clamp). Patriot/caminhões (5 parafusos) e "classic" (4) conferidos.

Pendente:

- ~~Scope da sniper~~ (feito): as linhas finas que cruzavam o centro, dentro do anel, eram as emendas dos
  4 quadrantes espelhados da máscara (`hud_sitesniper.png`/`hud_sitelaser.png`) amostrados em REPEAT;
  agora ficam em clamp (`RenderBridge::set_texture_clamped`). Rig `LCS_DIAG_SCOPE=1|2`.
- Depois: menu estilo GTA VI (seção 7).

Retorno do usuário (2026-12-01): o mundo sumindo em alta velocidade não acontece mais nos testes dele
(detector `lcs_worlddrop.log`: desde 2026-12-23 só com `LCS_DIAG_WORLDDROP=1`); o giro da moto ao frear em curva não foi percebido
(descartado); gotas de chuva na tela são recurso extra opcional (já funciona no Vice City Stories, pode ser
portado depois). Próximo: menu estilo GTA VI (seção 7).

## 9. Menu estilo GTA VI (2026-12-01, noite)

Commits `ea7fa45` (backend: desfoque + captura assíncrona) e `b3bea2e` (menu). Estrutura do GTA VI com as
cores do LCS:

- Hub: painel à esquerda sobre o jogo desfocado (passe `apply_menu_blur` no D3D12), logo LCS, itens Mapa /
  Jogo / Configurações / Mods / Trainer / Sair do jogo com os ícones do menu do iPad. Jogo abre o painel
  Salvar / Carregar / Iniciar novo jogo; Mapa abre a barra MAPA / REGISTRO / PROGRESSO (Q/E). Sair pede
  confirmação. Voltar sobe um nível; prompts do rodapé clicáveis.
- Fundo: degradê carmim + skyline de Liberty City (máscara feita na carga a partir de
  `assets/ipad/Textures_Shared/menu/Sub_menu_background.png`).
- Save/load: cartão com print de cutscene da última missão (`src/game/lcs_save_thumbs.cpp`, grava
  `thumbs/slot_<n>.bmp` ao salvar; `LCS_SAVE_THUMBS=0` desliga). Sem print: arte de loading do jogo.
- Confirmações: personagens recortados das artes oficiais (`launcher/assets/characters/art_*.png`, gerados
  por `tools/art/cut_characters.py` a partir de `Upscaled LCS Artworks/`, precisa de venv com rembg); Toni
  vem de `launcher/assets/mainmenu/toni_main.png`. A arte encosta na borda em que está cortada.
- Rig: `LCS_DIAG_MENU_SHOTS=1` captura todas as telas em `scratch/menu_*.bmp`.

## 10. Feedback jogando (2026-12-02)

Commits `1990850` (pools), `0cdb9bf` (HUD), `e29ad36` (print do save, luz da loja, sombras).

- **Soco / táxi / missão do JD / dois Kurumas**: 6 checagens de ponteiro (ped e veículo) comparavam o slot com
  os 70 originais; com os pools em 140, peds e carros do slot 70 em diante eram "inválidos". `BuildPedLists`
  tirava esses peds da lista de próximos (o soco só testa ela) e os comandos de script / garagens perdiam
  personagens e carros. Corrigido em `lcs_distance.cpp` após a ampliação. Soco: mesma causa do VCS
  (game-internals 12h de lá). Táxi, falha "JD lhe disse para repintar o carro" e Kuruma duplicado: causa
  provável, **não reproduzidos no rig** - confirmar jogando.
- **Prompts da caixa de ajuda**: chave GXT da ajuda atual (`current_help_gxt_key`) + tabela por frase em
  `lcs_subtitles.cpp` (`kb_sentence_keys`); "[K] ou [K]" iguais viram "[K]". Rig: `LCS_DIAG_HUDTIMER=3`.
- **Missão concluída / Wasted**: Pricedown medido contra a fonte bitmap (`LCS_DIAG_HUDTIMER=2`, `LCS_DIAG_FONT=0|1`).
- **Print do save**: só cenas cinematográficas (cutscene ou barras de cinema em missão), sem fade, com alguém
  no quadro (`RenderBridge::characters_in_view`). Rig: `LCS_DIAG_THUMBS=1` grava os candidatos.
- **Ammu-Nation**: luz "de vitrine" atrás da câmera enquanto a ajuda `CNTR33`/`A_H1` está na tela
  (`apply_display_light`). A sombra dinâmica não era a causa (testado com ela desligada).
- **Sombras dinâmicas iPad**: a opção do menu agora controla `CMenuManager::m_PrefsDynamicShadows`.

## 11. Segunda rodada de feedback (2026-12-02)

Commits `3b90462` (HUD), `7c1d54d` (mira / câmera), `4ed0869` (câmera sem mola).

- **Mira livre**: pedestres agora reagem à arma apontada (`LCSFreeAim::react_aimed_ped`: mesmas chamadas do
  lock-on, `CanSeeEntity` + `ReactToPointGun`). `DynarmicCore::call_nested_f` passa floats. **Não testado no
  rig** (o rig não entra na mira livre: `CPad::EnterFreeAim` nunca é chamado ali); `LCS_DIAG_AIMREACT=1` loga.
- **Mensagens grandes**: contorno do Pricedown fino como o bitmap (~5% das maiúsculas, 16 cópias acima de
  2,5 px); estilo 7 (`0x481efc`, "Missão de Taxista cancelada") passa pelo renderizador do port.
- **Câmera do carro**: tremia com a mira livre desligada (o gancho no meio de `Process_FollowCar_SA` só
  segurava o ângulo do mouse com ela ligada). Nova opção Configurações > Câmera > "Recentralizar câmera do
  veículo" (`camera.vehicle_recenter`): desligada, a câmera fica fixa na direção do mundo e só o mouse a gira.
  Rig: `LCS_DIAG_MOUSECAM=car`, `LCS_DIAG_RECENTER=0|1`.

## 12. Launcher com identidade própria (2026-12-02)

O LCSLauncher deixou de ser a cópia do launcher do VCS. Mesma organização (biblioteca à esquerda, abas, Home com
logo + JOGAR, pilha de ações à direita), visual do menu do jogo (`PRODUCT.md`, `.impeccable/surfaces/launcher.md`).

- **Identidade**: paleta carmim-crepúsculo (`ui/theme.h`), Oswald + Inter em `third_party/fonts/` (OFL), chips
  inclinados, seleção branca, régua carmim; o kit inteiro (`ui/widgets.cpp`: botões, cards, pílulas, linhas).
- **Arte**: logo Franken'Liberty (`launcher/assets/logo.png`) e Toni (`launcher/assets/toni.png`) no git; a cópia
  do jogador cobre a falta (`menu_LCSLogo.png`, `menu_sub_1.png`). Fundo da Home: o horizonte real do iPad
  (`Sub_menu_background.png`, a imagem em que o menu do jogo se apoia) grande, com as janelas dele vazadas para o
  céu; o crepúsculo, o sol nascendo atrás das torres, as estrelas, os aviões e as nuvens animados por cima
  (`screens/backdrop.cpp`). Sem a cópia do jogador, as torres desenhadas. `launcher/assets/home_bg.png` (ou
  `LCS_LAUNCHER_BG_FILE`), se existir, vira uma arte de fundo com o céu animado por cima. Ícones: os glifos do menu do iPad (`ui::icon`); prompts de botão: os mesmos PNGs
  do menu do jogo. `LCS_LAUNCHER_ART=ipad|none|scene` testa as alternativas nas capturas.
- **Setup**: no molde das outras páginas (chips das etapas, linhas com fio, ações "< Escolher >", painel embaixo).
- **Sons**: os do próprio LCS (NonPedBank 5522 mover, 5515 voltar, 5518 confirmar), reamostrados com sinc
  (Kaiser, 32 taps) + passa-baixa 8 kHz: a interpolação linear deixava imagens a -16 dB acima de 12,5 kHz (o som
  "crispy"); agora -61 dB. **O jogo ainda mixa com interpolação linear** (`openal_bridge.cpp`): mesmo efeito nos
  sons do menu do jogo; corrigir lá muda todo o áudio do jogo (pendente de decisão).
- **Configurações = as do jogo**: o launcher usa `RuntimeSettings` e o mesmo leitor/gravador do `lcs.ini`
  (`src/settings/settings_io.cpp`, compilado nos dois). Abas e linhas copiadas do menu do jogo (Jogabilidade, Tela,
  Gráficos, Interface, Câmera, Áudio; Controles = Esquema de controle + Controle com as teclas do
  `gtalcs/controls.ini`). As ~25 opções do VCS saíram; ao gravar, as chaves do VCS e os apelidos antigos somem.
  Com o jogo aberto as linhas ficam travadas (o menu dele grava o arquivo inteiro).
- **Painel de desempenho = o que o jogo vai consumir**: FPS esperado (1% low, ms), a parte da CPU e da GPU que o
  jogo ocupa, RAM e vídeo, para as opções escolhidas (`launcher::perf::expected`). Ordem: o benchmark com essas
  mesmas opções (`perf_bench.ini`) ou a última partida (`perf_last.ini`, gravado a cada 30 s de gameplay; nunca com
  `LCS_HIDDEN_WINDOW=1`); senão uma estimativa: a medição deste PC com outras opções, movida pelo peso das opções; ou
  o PC de referência (5800X + RX 7700 XT) escalado pelo processador (núcleo único) e pela placa (tabela de modelos).
  Botão **Medir desempenho**: `lcs.exe` oculto e mudo com `LCS_BENCHMARK=1` (save mais recente só leitura, ou jogo
  novo; 6 pontos fixos às 20 h, 3 s de streaming descartados + 7 s medidos cada; ~80 s), mede FPS e o consumo do
  próprio processo (`GetProcessTimes`, working set, VRAM por DXGI, GPU por PDH do PID). `LCS_BENCH_SET=chave=valor,...`
  muda opções só na memória (calibração).
- **Calibração (2026-12-02, 720p, sem limite)**: o jogo ocupa ~1,07 núcleo e é limitado pela CPU (GPU < 12%).
  Baixo 260 FPS, padrão 200, tudo no máximo ~100, ruído ±7% entre rodadas iguais. Modelo:
  `CPU ms = 3,61 + 0,32·raio HD + 0,39·distância + 4,49·população²·densidade` (`model/perf.cpp`, `kCalib`).
- **lcs.conf**: o jogo pega modo de tela, V-Sync, limite de FPS, brilho, contraste e saturação do
  `gtalcs/lcs.conf` ao iniciar (depois do `lcs.ini`); o launcher agora lê esses seis de lá e grava de volta só as
  linhas que mudam (como o menu do jogo), só se o arquivo existir.
- **Removidos**: o mockup `screens/gamemenu.cpp`, `fundo.png` e os `.wav` do VCS. Ainda do VCS no git: `grid.png`,
  `hero.png`, `icone.png`, `launcher.png/.ico` (arte da Steam e ícone) - trocar pela arte do SteamGridDB
  (jogo 33713; a página não abre sem JavaScript: precisa da chave da API do usuário ou dos arquivos baixados).

## 13. Desempenho e memória (2026-12-02)

- **RAM 9,3 GB -> 1,5 GB**: o jogo liga, como mapa de reflexo dos modelos, a textura `0x3F000000` (um float 0,5:
  `_renderDeferredModels` -> `C_DeferredBatchManager::Render` lê `+0xF8` quando a textura não tem `impl`, igual ao
  original). A tabela `tex_ptrs` do D3D12 (ponteiro por id) cresceu até esse id: 1 bilhão de entradas, 8 GB zerados
  e residentes. As tabelas densas por id (`tex_ptrs`, `prog_ptrs`, `raw_gpu_bufs`, `m_buffer_ptrs`) cobrem só ids
  < 2^20; acima disso, o mapa (`kDenseIdLimit`). Achado com o mapa de regiões do processo (VirtualQueryEx: uma região privada de 8064 MB, toda
  residente e zerada) e um log do id na hora em que a tabela cresce.
  `LCS_DIAG_BIGALLOC=1` registra alocações >= 64 MB do jogo (nenhuma: os 8 GB eram do port).
- **Vulkan** (mudou em 2026-12-23: existe e é opção, ver [AUDITORIA_LANCAMENTO_2026-12-23.md](AUDITORIA_LANCAMENTO_2026-12-23.md) §3). Na época: `src/graphics/r_vulkan` são stubs vazios desde o commit inicial e o jogo sempre inicia em
  D3D12 (`main.cpp`). A opção "API gráfica" (menu do jogo, F2, launcher) mostra só Direct3D 12 e diz isso;
  `display.renderer` limitado a 0.
- **Onde vai o tempo** (`LCS_PROFILE=1`, a cada 600 quadros de gameplay): a thread principal gasta ~11-12 ms por
  quadro sem limite: ~60% código do jogo no JIT (single-thread por natureza), ~30% desenho do port (lotes de mundo e
  modelos: preparo 0,2-0,35 ms + emissão 1,3-2 ms; `Present` 0,4-1,3 ms na janela oculta, sem espera de GPU), mutex
  do jogo 3.500-11.000 por quadro. `LCS_DIAG_AUDIT=1` detalha o quadro do D3D12.
- **Mutex e despacho de HLE**: cache por thread endereço -> mutex (os objetos são imortais) e tabela indexada de
  SVCs no lugar do hash: mutex ~2,5x mais barato (0,1-0,4 ms por quadro). `LCS_NO_MUTEX_CACHE=1` desliga (A/B).
  Benchmarks iguais variam ±7% entre execuções (o PC em uso pesa mais que ganhos desse tamanho).
- **Pendentes medidos**: texturas criadas e enviadas na thread principal (1,4-6 ms nos quadros com 8-28 texturas
  novas: as engasgadas do 1% low); o buffer de upload de 96 MB por quadro enche nos teleportes e força uma espera
  total da GPU (`split_command_list_and_wait`, 20 vezes no tour); 4,2 GB de memória comprometida mas não tocada.

### 13.1 Engasgadas de streaming e shaders (2026-12-02, tarde)

- **Medição**: `LCS_DIAG_AUDIT=1` agora separa `texwait` (draw esperando a decodificação de uma textura pedida no
  mesmo quadro), `texrec` (upload gravado pelo draw), `bufup` (cópias de buffer) e `vscomp` (compilação de variante
  de VS). Nos quadros lentos do tour: `texwait` até 40 ms (PVRTC 4bpp 512x512 com mips) e PSO 9-16 ms, 92% dele
  `D3DCompile`. Buffers: ~0.
- **PVRTC 4bpp em SSE2** (`decode_pvrtc4_rgba8_sse2`): mistura bilinear separável, idêntica bit a bit à referência
  (`LCS_DIAG_PVRTC_VERIFY=1`: 4000 texturas, 0 bytes diferentes; `LCS_PVRTC_FAST=0` volta à antiga). `texwait` no
  tour 327 -> 105 ms, quadros > 20 ms 72 -> 27, workers 18,6 -> 11 s.
- **Cache de shaders em disco** (`ShaderBlobCache`, `build/shaders/dxbc_cache.bin`): segunda sessão 121 shaders do
  cache, 0 compilados; PSO em gameplay 183 -> 18 ms. Capturas iguais (`tools/bench_shot_compare.py`).
  `LCS_SHADER_CACHE=0` desliga.
- **Launcher**: o "SCSKiller" era encenação (hash dos .glsl num arquivo que o jogo não lia, contagens inventadas,
  log demo). Agora "Cache de shaders" mostra o cache real e "Aquecer" roda o tour do benchmark oculto com
  `LCS_SHADER_WARMUP=1` (não grava `perf_bench.ini`). A base de RAM da estimativa foi remedida: 1430 MB.
- **Rejeitado: cópia de textura para a memória de upload nos workers** (backup em `scratch/*.staging.*.bak`). Tirava a
  cópia da thread principal e os 20 `split_command_list_and_wait` do tour, mas alongava cada job (buffers UPLOAD
  novos ~0,7 ms) e o `texwait` crescia mais do que a cópia economizava; em carregamentos sem quadros os buffers se
  acumulavam (+600-900 MB de RAM). A/B de 4+4 execuções: sem ganho na thread principal.
- **Texturas em heaps de 64 MB** (`TextureHeaps`, `CreatePlacedResource`): criar uma textura committed custava
  ~0,7 ms (a alocação no kernel; criar sem zerar não mudou nada), 37% de cada job. Agora: criação 6,1-7,7 s ->
  0,7-1,8 s no tour, jobs 12-14 -> 7-8 s, `texwait` 112-183 -> 57-63 ms, VRAM 2705 -> 2631 MB (4 KB de alinhamento
  nas texturas pequenas), mesmo FPS (A/B intercalado). O bloco de cada textura fica nela (private data): uma
  liberada por outro caminho só deixa o bloco sem uso, nunca entregue duas vezes. `LCS_TEX_PLACED=0` desliga.
- **Medir com o PC em uso**: execuções iguais variaram de 34 a 75 FPS com outro programa pesado aberto. Comparar só
  A/B intercalados do mesmo lote.
- **`split_command_list_and_wait` fica**: os ~20 por tour são todos por upload e só acontecem em quadros de
  carregamento (400-1700 ms) ou de chegada de teleporte (50-117 ms, 100-245 texturas novas), onde a espera da GPU é
  pequena perto da cópia e da decodificação. Um buffer de upload extra no lugar dele não pagaria o risco.
- **Próximo**: picos do código do jogo (20-28 ms) e `Present` bloqueando (~17 ms) em alguns quadros; medir dirigindo
  (streaming gradual) em vez de teleportes.

## 14. Sessão 2026-12-16/17 (Fases 1–4 concluídas, 10 commits locais)

Executado passo a passo em TDD + `code-review` (Standards + Spec) com suíte unitária C++20 em `tests/` (9 alvos CTest, `ENABLE_TESTS=ON`):

1. **Verificações da Fase 1**: zoom da sniper pela roda do mouse (`4ed55b7`) confirmado em `LCS_DIAG_SCOPE=2` (`scope_0.bmp` × `scope_1.bmp`); missões `m11` (Ambulância), `m12` (Vigilante) e `m14` (Bombeiro) conferidas no `main.scm` (usam `op3c8`/`TIMERA`/`GET_GAME_TIMER`, sem decremento por FPS).
2. **Controle moderno em veículos (`0dde996`)**: adaptação do layout GTA VI para o LCS (`src/input/pad_remap.h`, `src/input/pad_prompt_resolve.h`): L1/R1 olham lados (ambos = trás), D-pad ←/→ rádio, X/A freio de mão (War R1), O/B atira, L2/R2 freio/acelerador, L3 buzina/sub-missão, R3 olha trás; prompts, menu e launcher atualizados. Verificado em `LCS_DIAG_PADMAP=1`.
3. **Áudio sinc polifásico (`a56a2d2`)**: `src/audio/polyphase_sinc.h` (64 fases × 32 taps Kaiser, 8,3 KB em L1) integrado em `openal_bridge.cpp` com fallback `LCS_AUDIO_SINC=0` (>55 dB de rejeição de imagem em 25→44,1 kHz).
4. **Assets LCS no launcher (`2a5e15b`)**: `tools/art/gen_launcher_assets.py` substituiu `grid.png`, `hero.png`, `icone.png` e `launcher.ico` (horizonte carmim de Liberty City + Toni + logo Franken'Liberty); `LCSLauncher.exe` recompilado.
5. **Despawn de veículos distantes (`6c07834`)**: `src/game/vehicle_despawn_policy.h` + detour ARM64 em `CCarCtrl::PossiblyRemoveVehicle` (`0x3b521c`) forçando remoção de veículos aleatórios (`m_nCreatedBy == 1`) >380 m mesmo na tela (`LCS_FAR_VEH_DESPAWN=0|raio`).
6. **Auditoria de 30 Hz completa (`85524cd`, `d17537f`)**: `src/game/fixed_rate_30hz.h` + 54/54 sites de `CTimer::m_FrameCounter` em `lcs_physics_timing.cpp` (`LCS_30HZ_SITES=0`) + gancho opt-in `LCS_SCRIPTS_30HZ=1` em `CTheScripts::Process` (`0x8029b8`).
7. **HD World assíncrono + rebuild rápido (`4a0f578`)**: `src/game/hd_world_async.h` (worker RAII com geração + poda de prefetch, `LCS_WHD_ASYNC=0`), bitset O(1) `area_disallowed` com `is_game_hour_in_range` em C++ e rebuild único por quadro em `on_world_update_post`.
8. **Liberação assíncrona de VRAM (`522c8e9`)**: `src/graphics/async_resource_releaser.h` integrado em `d3d12_backend.cpp` (`LCS_ASYNC_VRAM_FREE=0`), reduzindo `p99` de 48,8 → 31,4 ms e quadros >33 ms de 13 → 2 no cruzeiro A/B.
9. **Dynarmic Fast-FP (`91b7bea`)**: `src/cpu/jit_opt_config.h` (`Unsafe_ReducedErrorFP | Unsafe_InaccurateNaN | Unsafe_IgnoreStandardFPCRValue`, `LCS_JIT_FASTFP=0`) com `static_assert` de paridade em `dynarmic_core.cpp`.
10. **Gotas de chuva na tela (`5d1315c`)**: port do Xbox Rain Droplets do `vcs-agent` (`src/game/lcs_rain_droplets.h` + passe D3D12 pré-HUD com refração em `ps2_scene_copy_tex`, `LCS_RAIN_DROPS=0`, `LCS_DIAG_RAIN_DROPS=1`), inspecionado visualmente.
