# Handoff — estado do projeto em 2026-12-29

## 0. Retomar aqui (2026-12-29)

**Lançamento:** em 30/12/2026 o usuário mandou lançar a 1.0.0. Ela sai da `main` com `exp/crouch-vcs`, que já inclui
`exp/car-dents`: agachar e mira iguais aos do Vice City Stories, lataria que amassa, e amassados, execuções e desmembramento
ligados por padrão. Veja se saiu com `gh release view v1.0.0`; se não, continue em "Próximos passos".

### Feito desde 27/12

| Item | Commit | Conferido |
| --- | --- | --- |
| Missão "Assassinato" falhava no fim da ligação | `78984a4` | pelo usuário, jogando |
| Rádio tocava com o jogo pausado | `4d4ae97` | só por testes nossos |
| Freio de mão das motos | `32e2110` | só por testes nossos; o efeito não foi medido em separado |
| Direção com esquerda/direita rápidas | `219b260` | só por teste unitário; o defeito não foi reproduzido em jogo |
| Fumaça do escapamento acelerada | `dadf90e` | só por testes nossos |
| Carros deixados com motor ligado | `f16686a`, `925124c` | só por testes nossos; o som do carro não foi medido |
| Minimapa tremia | `daf83bb` | só por testes nossos |
| Costuras do chão | `48b0906` | só por testes nossos |
| Câmera nas paredes | `516c186` | só por testes nossos; o custo dos raios não foi medido |
| Entrada e saída da mira livre | `6699106` | só por testes nossos |
| FSR 3.1 e 4.1 em Vulkan | `6f5dd54` | só com janela oculta |
| FSR 3.1 e 4.1 em D3D12 | `c14d6cf` | só pelo Proton, com janela oculta |
| Versão 1.0.0 e notas ([NOTAS_1.0.0.md](NOTAS_1.0.0.md)) | `dd3c1ce` | |
| Estimativa do launcher com o FSR | `3d2ac27` | |
| Instrução de mirar a câmera mostrava Espaço | `304db83` | por captura no rig; os botões de controle só por teste unitário |
| Fundos dos textos pretos, faixa das legendas, cores e rolagem dos menus | `6828da0` | por capturas; arrastar a rolagem não foi testado |
| Modo de câmera (V) gravado a pé e em veículo | `3767960` | no rig, com `CCamera::Init` e reabrindo o jogo; entrar em apartamento não foi testado |
| Detalhe distante do HD World que o prédio de longe já cobre | `0f025d5` | medido e comparado em capturas em 1282,-691 e em Harwood; dirigindo, não foi testado |
| Limite de pedestres por zona (`zone_population.h`), pedido do usuário | commit "Pedestrians: the limit follows the zone" | contado no rig de manhã: Portland View 85 para 32, docas 24, Red Light 86; noite e as outras ilhas não foram testadas |
| Benchmark em pontos escolhidos (`LCS_BENCH_SPOTS`) | `b3af982` | |

Decisões do usuário que não devem ser desfeitas:

- O freio de mão da moto deve permitir cavalo de pau, mas a moto não pode "deslizar loucamente", como no primeiro código.
- O jogo guarda de propósito os dois últimos carros usados: eles ficam, só que com o motor desligado.
- Balões, avisos, contador de FPS e caixas do mapa: preto simples, sem borda e sem linha carmim.
- O modo de câmera escolhido com V vale até o próximo V.

Em `3d2ac27` o GitHub Actions passou inteiro, com MSVC, e os 4 pacotes não têm arquivo do jogo. Os 22 testes unitários
passaram com o limite de pedestres por zona. O pacote Linux montado localmente foi extraído numa pasta limpa e compilou o jogo.

Desempenho em 1282,-691 olhando para 30° (queixa do usuário, 58 FPS): o limite é a CPU, com três custos somados. O detalhe do
HD World custa de 2 a 3 ms, e `0f025d5` recupera cerca de 1. Uma multidão de 85 pedestres (`world.ped_density=100`) custa de
3 a 6 ms; ali o limite por zona agora a reduz a cerca de 32. O resto é a vista em si (13 ms, contra 7,5 ms olhando para 270°). Com vsync a 75 Hz o quadro precisa caber em 13,3 ms.
Controles ligados ao PC mexem na câmera mesmo com a janela oculta: para medir, passe `SDL_GAMEPAD_IGNORE_DEVICES`,
`SDL_JOYSTICK_BLACKLIST_DEVICES` (os dois com `0xVID/0xPID`) e `SDL_JOYSTICK_HIDAPI=0`.

- Objeto de missão que não sumia (a carne da Dead Meat, MAC4): `DELETE_OBJECT` (comando 0x10d, `libGame+0x3e29f0`)
  ignora handle acima de 0x1dd00 (vaga 477), e a nossa lista de objetos tem 950. O limite agora segue o tamanho da lista
  (`lcs_distance.cpp`). A carne (modelo 4024) não estava nos saves 1, 5 e 9 do usuário,
  gravados perto da hora do defeito. A van sumir é do script original (`DELETE_CAR` em 0c9afd).
- Linha no meio do rosto do Casa: a costura do espelhamento usa u = 128/255 x 2 = 1,004 e, com a textura em repetição,
  pegava o lado oposto. `RenderBridge::clamp_character_edges` prende na borda, por eixo, a textura dos personagens cuja
  malha não passa do fim dela. Quem usa o segundo ladrilho (1 a 2) segue como antes.
- Teste: `LCS_DIAG_MISSION_OBJECT`, `_OBJSLOT` e `_SHOTS` (ver `lcs_mission_test.h`).

### Execuções (na `main` desde 29/12)

`src/game/lcs_execution.cpp` (o jogo) e `src/game/execution_data.h` (os formatos do mod, com teste). Só existem com o mod
Ultra Violence, que o jogador baixa; as próprias do port saíram por decisão do usuário (último commit com elas: `6f382b2`).
**Nada do mod entra no repositório.** Opção `enhance.executions`, 0 ou 1.

- Launcher, aba MODS, primeira linha: Baixar abre a página do mod e espera; quando o zip aparece em Downloads,
  `tools/ultra_violence.py` confere e copia só `manhunt/` e `manhunt2/` para `modloader/Ultra Violence/`. O jogo lê o mod ao
  abrir.

- Os ossos do San Andreas e do LCS têm os mesmos números e eixos (só os dedos dos pés mudam): a pose é a rotação da
  animação sobre os comprimentos dos ossos do próprio personagem, escrita logo antes de ele ser desenhado.
- Início: gancho em `CPlayerPed::ProcessPlayerWeapon`. Câmeras: gancho da câmera livre, com o plano próximo em 0,1 m
  (o de 0,9 m do jogo cortava as cabeças). Som: `OpenALBridge::play_clip`. Morte: `CPed::InflictDamage` no fim.
- Só começa com a mira segurada na vítima (`CPad::GetTarget`); quem está na mira por trás não levanta as mãos
  (gancho em `CPed::ReactToPointGun`).
- Testemunhas: até 12, a 15 m, com linha de visão, param e assistem (`mh2watch.ifp`); depois gangues atacam, os outros
  fogem. O crime e cada tiro entram na lista de eventos do jogo.
- Polícia (`police_sees`): qualquer policial vivo, a pé ou em viatura, a até 40 m, virado para a cena (ou a menos de 8 m) e com
  linha de visão (veículos e objetos não tapam) dá uma estrela na morte; duas se a vítima é policial. Vale até a cena acabar.
- Corpos (`lay`): no fim da animação, cada corpo é inclinado e baixado (ou erguido) até encostar no chão que tem embaixo.
- Cada tiro: `FireInstantHitParticles` (clarão, luz, fumaça) e uma bala a menos.
- Mãos: `.hands` (`MHH2`/`MHH4`) diz onde cada mão segura; o alvo é corrigido pela diferença entre a vítima de lá e a
  daqui, e o braço dobra até ele. A grossura do corpo (40 números no começo do arquivo) não é usada.
- As do mod, conferidas no Vulkan pelo `LCS_DIAG_EXEC`: armas 3, 5, 6, 7, 8, 10, 11, 17, 19, 22 e 26. Fora, por decisão do usuário:
  saco, arame e outras armas que o LCS não tem. Falta: execuções de salto.

### Agachar

`src/game/lcs_crouch.cpp`: C, ou L3 no controle. O LCS tem toda a mecânica do Vice City; só `CPad::DuckJustDown` devolvia 0.
Correr, pular ou entrar num carro levanta. A tecla C deixou de olhar para trás a pé.

- Andar e rolar: `crouch_motion.h` (passadas, joelhos e rolamento calculados, com teste) e `lcs_crouch.cpp`. Nenhum arquivo de
  animação: funciona no pacote de lançamento. O `ped.ifp` do San Andreas não pode entrar no repositório nem no pacote.
- As regras são as do San Andreas (conferidas no gta-reversed, sem copiar código): sem mirar, vira e anda para onde o
  direcional aponta; mirando, avança e recua, e o direcional todo para o lado rola. Atirar para; rolando não se atira.
- A velocidade vai em `ped+0x5c0` antes de `CPed::UpdatePosition`, então paredes e rampas são do jogo. O jogo vira o agachado para
  a câmera a cada quadro; `Motion::heading` guarda a direção dele.
- No `LCS_DIAG_CROUCH`, use `LCS_BENCH_SPOT_SEC` de até 21: o benchmark segura a direção nos primeiros 30% desse tempo.
- Em 30/12 as poses, o rolamento, as transições e a câmera passaram a ser os do Vice City Stories (`vcs_crouch.cpp` e
  `vcs_crouch_motion.h` do gta-vcs-recomp), que o usuário aprovou. Parado sem mirar: `crouch::rest`. Mirando parado, a pose é a
  do jogo; os braços da pistola, do revólver e da Tec9 voltam um pouco (`bend_arms`). Pistola e Tec9 numa mão só, com o braço
  esquerdo solto, e revólver nas duas: o usuário pediu para deixar assim.
- Depois de um tiro sem mirar, a arma fica erguida 0,8 s (`kLinger`), para clique após clique não ir e voltar. `fix_shotgun`
  corrige, só enquanto ele está agachado, os tempos das escopetas no `CWeaponInfo`: os do jogo seguram a mira com o cano para cima.
- Câmera agachada: três funções trocadas no GOT (`CCam::Process_AimWeapon`, `Process_FollowPed_SA` e
  `GetFreeAimPositionAbovePlayer`). Mirando, 1,65 m atrás, 0,45 m à direita e 50 graus, sem mostrar as pernas; o pivô da mira
  livre desce junto (`crouch_camera_drop`). `LCS_CROUCH_CAMERA=0` deixa a do jogo.
- A pose é uma direção por osso (`crouch::pose_of`, `crouch::rest`, `crouch::roll_pose`), montada dos pais para os filhos como o
  `RslTAnimTreeUpdateMatrices` do jogo; as pernas saem de onde os pés pisam (`crouch::step_of`). Neste esqueleto as coxas (41 e
  51) são filhas da coluna (2), não da bacia (1): "da coluna para cima" leva as pernas junto, e mirando o Toni flutuava parado.
- O `sa_ped.ifp` do mod não é mais lido (foi usado só na build de 29/12): o agachado é sempre o nosso.
- Baixar a arma troca a animação agachada (0x9b) por uma de pé, e `CPed::Duck` então apaga a marca (bit 36): `keep_crouched` a
  mantém viva. A pose mostrada é guardada também de pé, porque é dela que parte a transição (vazia, o corpo encolhia).
- `keep_crouched` só fora da mira e do ataque: mirar agachado é outra animação (0xca; recarregar, 0xcc), e mantê-la à força
  impedia de mirar e de atirar. Entre uma e outra o jogo passa pela pose em pé; `complete_crouch` corta isso.
- Soltar a mira durante a recarga agachada (0xcc) tira todas as animações de uma vez, e `CPed::Duck` levantava o Toni no quadro
  seguinte. Por isso `keep_crouched` também roda na atualização de posição, quando o estado volta a 1. Conferir com `26:f`: só `flags 0 -> 3`.
- `CPed::SetAttack` não começa o tiro com algo sólido encostado no peito (esfera 0,2 m à frente), com qualquer arma. No lugar padrão
  do teste, `17:f` chega na parede da loja antes de atirar agachado e parece defeito da pistola; começar em `910,-428` dá espaço.
- Depois de mexer aqui: `LCS_DIAG_CROUCH=17:a`, `17:b`, `17:m`, `19:a` e `26:a`, cada um com `tools/check_crouch.py`.
- Soco, lâmina e granada levantam o Toni: o jogo não tem golpe agachado. Lança-foguetes, lança-chamas, M60 e minigun (30 a 33)
  levantam já ao mirar, porque também não têm tiro agachado; ele continua em pé depois.
- Pneus (`lcs_tyres.cpp`): o jogo só põe os pneus no caminho da bala nas armas em primeira pessoa; nas outras, um pneu só
  estourava por sorteio num acerto na lataria. Agora vale para todo tiro do jogador, também de dentro do carro (este sem
  teste). A escopeta não passa por `DoBulletImpact`: `watch_pellets` olha a linha de cada chumbo.
- Alcance dos tiros (`LongShot`, mesmo arquivo): a bala do jogo é uma linha do tamanho do alcance da arma no `weapon.dat`
  (pistolas, Tec9, Ingram e SPAS 30 m, Uzi e MP5 45, escopeta 40, a de cano curto 15, M60 e minigun 75, fuzis 90), e quem está à
  vista além disso não era atingido. Só durante os tiros do jogador ela vai a 200 m (escopetas 60); os outros personagens e a
  mira automática ficam como eram. A sniper usa um projétil próprio e não depende disso.
- Pedestre fora da tela pode ter os ossos longe de onde está, e aí nenhuma bala o atinge. Das 55 pessoas na tela (de 120 a 200 m)
  conferidas com `LCS_DIAG_TYRES=people`, nenhuma escapou de todas as linhas; 5 escaparam de alguma.
- Mira travada (29/12), em `lcs_free_aim.cpp`. Causas:
  - Pulando, caindo ou derrubado, o jogo não chama `ProcessPlayerWeapon`: a mira girava sozinha e a câmera ficava parada. Agora a mira
    sai (`ClearWeaponTarget`), a câmera gira livre e a mira volta sozinha. Com `LCS_DIAG_CROUCH=26:z`, sementes 2, 4 e 6: 4 travadas
    antes, nenhuma depois. A câmera fica presa nos primeiros 30% de cada ponto do teste, por causa do próprio teste.
  - Correndo com o botão de correr, o jogo não mira. Agora mirar vence correr.
  - Na luneta e no lança-foguetes o jogo só lê o analógico esquerdo. Agora o direito também mira, mais devagar conforme o zoom.
- Tiros em veículos (29/12), em `src/game/lcs_vehicle_shots.cpp`:
  - Helicóptero cai com mais de 500 pontos, e o jogo somava 4 por bala, de qualquer arma. A do jogador soma o dano da arma (20 a 100):
    21 tiros de pistola, 13 de fuzil. Foguete: a checagem do jogo derruba a 5 m; um foguete disparado de verdade não foi testado.
  - `CWeapon::CheckForShootingVehicleOccupant` só roda sem alvo, e o ponto da mira livre conta como alvo. Agora a bala do jogador (a do
    rifle de precisão também) procura a cabeça de motorista e passageiros, quebra o vidro e mata. O corpo fica no banco no estado 0x37,
    o que os scripts leem como morto, e sem cabeça, com o desmembramento ligado. O jogo o arrastaria para fora ou apagaria.
  - Enquanto Toni entra no carro o corpo volta a contar como sentado (0x32), senão ninguém o tira do banco. Puxado, ele cai no ponto
    mais baixo da animação; o fim dela o deixava em pé.
  - Limites: só carros. Os vidros laterais não são peças separadas no modelo: caem cacos com som, mas o vidro continua desenhado.
    Entrando pela porta do passageiro, o corpo some. Falta testar no trânsito e numa missão com alvo dentro de um carro.
- Classic AXIS (mod de III e VC), código público lido em 29/12 (sem licença: só estudo, nada copiado). O que faltava aqui e entrou,
  em `src/game/lcs_aim_walk.cpp`: andar para todos os lados na mira livre e a seta de vida sobre a cabeça de quem está na mira.
  - Os passos são do próprio LCS: grupos de animação 0x36 a 0x38 (costas, esquerda, direita), que o jogo não usa. O jogo continua
    dono da velocidade e das paredes; o código só escolhe o grupo e vira o deslocamento para onde o analógico aponta.
  - A animação de mirar com as duas mãos (201) segura o corpo todo. Andando, os nós da raiz, da pelve e das pernas ficam sem
    quadros e os recebem de volta ao parar; o tronco recebe ao desenhar o giro que a raiz dava, metade em cada vértebra. Esse giro
    é lido a cada quadro no tempo e no peso atuais da animação: lido uma vez só, quem já vinha andando ou recarregava ficava torto.
    `CWeapon::Fire` recebe o cano já virado, senão o traço sai do lado.
  - Quem está na mira é achado pela linha da câmera, não pela do personagem, que passa ao lado do círculo.
  - Já existiam: troca de arma bloqueada na mira, levantar com arma sem tiro agachado, câmera e reação. O ângulo de braço opcional
    do mod imita o do LCS: aqui é o nativo (pistola a até 4 graus da horizontal com a mira reta).
  - Lança-foguetes mira em primeira pessoa e fica parado, como no original. A tecla de andar vale na mira.
  - Não verificados no LCS: os consertos do mod para o cano da minigun, a recarga rápida, o pulo e a precisão da mira automática, que são do VC.
- Aberto, anterior a isto: `LCS_BENCH_SPOTS=-1200,-620,14,270` (salto de ilha) cai em `cWorldStream::SwapToStreamedSector`.
- Corpo inteiro ao mirar (`pose_blend.h`, 30/12): de uma pose a outra os ossos giram; misturar as matrizes deixava o jogador
  fino como papel. Andando em pé com arma de duas mãos, o tronco é o da corrida, quase de frente para a mira; só braços e cabeça
  guardam o giro da animação de mirar. As pernas, que aqui pendem da coluna, seguem o passo, também na diagonal. Lança-foguetes,
  lança-chamas, M60 e minigun miram só parados. `check_crouch.py` acusa osso encolhido e cintura torcida.
- Nas execuções ninguém tem a colisão do jogo: `find_room` confere o caminho dos dois e afasta a cena da parede em até 1,2 m; sem
  espaço, sai o ataque comum do jogo.
- Não conferido: paredes, escadas e rampas agachado, meio direcional, teclado e controle de verdade.

### Desmembramento (na `main` desde 29/12)

`enhance.dismemberment`, ligado por padrão (pedido do usuário): `src/game/lcs_gore.cpp` e `gore_math.h`, no método do VCS (`vcs_gore.cpp`).
O pedestre é desenhado duas vezes, com os ossos do membro encolhidos em uma e todos os outros na outra. Os hooks entram antes
de `CPed::InflictDamage`, `RemoveBodyPart`, `PreRender` (só vtables) e `CEntity::Render`; os endereços e campos estão no código.

- Conferido com `LCS_DIAG_GORE` em Vulkan (Linux) e D3D12 (Proton): cada braço e perna, cabeça por fuzil e por katana,
  motosserra, granada, foguete, pistola no peito, soco; desligado, nenhuma parte é desenhada.
- Explosão que mutila é a arma 12 (granada) ou 30 (foguete). A 39 não arranca nada, como no original.
- Quem nunca foi desenhado tem os ossos na origem do mundo: fica inteiro.
- Uma arma de fogo precisa de vários tiros no mesmo lugar (`hits_needed`); os dados em quem já caiu vêm de `CWeapon::DoBulletImpact`.
- Não conferido: golpes dados jogando, pessoa reanimada pelo médico, vaga do pool reaproveitada, MSVC.
- Limites: o corte tem cor de pele ou roupa; a parte some se o corpo sair da tela; a trajetória não vê paredes.

### Próximos passos

1. **Teste do usuário** no `lcs` já instalado na pasta do jogo: FSR 3.1 e 4.1 em tela cheia, esquerda/direita rápidas no
   carro e freio de mão da moto. Corrigir o que falhar.
2. **Publicar** (autorizado em 30/12):
   1. (feito em 29/12) juntar `feature/vulkan` e `exp/dismemberment` à `main`;
   2. esperar o GitHub Actions da `main`, baixar os pacotes dele e rodar
      `python3 -I tools/release.py --check ARQUIVOS --game-files LISTA`. Não publique o launcher compilado no PC de
      desenvolvimento: ele exige GLIBC 2.38;
   3. criar a tag `v1.0.0` e a release com os 4 pacotes, os `.sha256` e o texto de `NOTAS_1.0.0.md`;
   4. trocar "Vulkan 1.4" por "Vulkan 1.3" na descrição do repositório;
   5. fechar a issue #6 (Vulkan) e deixar a #1 (HD World) aberta.
3. **Depois da 1.0.0:** a lista abaixo.

### Aberto

- Com o mouse solto por 1,25 s, a câmera do veículo volta ao lugar com um salto de 2 a 4 m.
- Cabos muito finos ficam pontilhados em movimento com o FSR. O custo do FSR por quadro não foi medido.
- O FSR 4.1 em Vulkan gera 8 erros de validação, todos nos shaders da AMD (formato de imagem); sem efeito visto na imagem.
- O halo ao girar a câmera não é do FSR: é o rastro do efeito de PS2 e some com `ps2.pipeline=0`.
- A travessia da origem de setor com o FSR não foi vista em jogo.
- O `build.py` sempre roda a configuração; por leitura, uma compilação sem internet baixa a DLL da AMD na próxima vez.
- O uso de memória cresce pelo Proton; o usuário acha o crescimento normal.
- A lista "Aberto" de 27/12, abaixo: troca de ilha (meta: menos de 50 ms), fechamentos de 18/12, história completa e Windows real.

### Como trabalhar

- Compile no clone separado: `LCS_BUILD_DIR=$HOME/.cache/lcs-recomp-projetos python3 -I tools/build.py [--quick] [--launcher]`.
- Rode o jogo sempre com `LCS_HIDDEN_WINDOW=1`. Não compile nem instale com o jogo aberto.
- Enviar o branch de trabalho não precisa de autorização; `main`, tags e releases precisam. Isto substitui a regra de
  `git push` da §1.

> **2026-12-27, rumo à 1.0.0 (31/12):** o desenvolvimento passou para o Linux (CachyOS); não há mais PC com Windows.
>
> - **Windows:** o `lcs.exe` é compilado no Linux e testado pelo Proton, em D3D12 e Vulkan ([DIAGNOSTICO.md §1.1](DIAGNOSTICO.md)).
> - **GitHub Actions** (`.github/workflows/build.yml`): compila com o MSVC e no Ubuntu, roda os testes unitários e gera os
>   pacotes. Antes de publicar, baixe-os e rode `python tools/release.py --check ARQUIVOS --game-files PASTA`.
> - **Compile num clone separado** da pasta do jogo: a compilação copia o executável para a raiz.
> - **Aberto:** engasgo na troca de ilha (linha 2 da §4), fechamentos de 18/12 (sem dump guardado e sem causa), missões
>   jogadas do começo ao fim e o teste num PC com Windows real.
>
> As §§1 a 3 e 5 são de novembro: os caminhos `D:\` e as regras das junctions valem para aquele PC.

Leia este arquivo antes de qualquer outra coisa. Ele registra onde o trabalho parou,
o que está compilado agora, o que está aberto e a ordem recomendada para continuar.

> **Rodada 4 de feedback, de novembro, já commitada** (ícones das telas de ajuda, pisca do táxi,
> timer das missões, buzina × sub-missões) está em [HANDOFF_RODADA4.md](HANDOFF_RODADA4.md),
> histórico daquela rodada.

> **2026-12-23:** estado mais recente, Vulkan, correções e plano de lançamento em
> [AUDITORIA_LANCAMENTO_2026-12-23.md](AUDITORIA_LANCAMENTO_2026-12-23.md).

Documentos relacionados:

- [ARQUITETURA.md](ARQUITETURA.md) — como o executável funciona (ELF + Dynarmic + HLE + D3D12).
- [HD_WORLD.md](HD_WORLD.md) — streaming de células HD, distâncias, população.
- [PERFORMANCE.md](PERFORMANCE.md) — medições, gargalos e plano de paralelismo.
- [DIAGNOSTICO.md](DIAGNOSTICO.md) — variáveis `LCS_DIAG_*`, rig de cruzeiro, instrumentação temporária.
- [CONFIGURACAO.md](CONFIGURACAO.md) — chaves do `lcs.ini`.
- [AUDITORIA_30HZ.md](AUDITORIA_30HZ.md) — leitores de `CTimer::m_FrameCounter`, site a site, e o
  desenho da correção de 30 Hz (próximo trabalho grande).

---

## 1. Regras de isolamento (obrigatórias)

- Trabalhe **somente** em `D:\Games\LibertyStories-launcher`.
- **Não altere** `D:\Games\LibertyStories`, `D:\Games\LibertyStories-ipad-test` nem
  `D:\Games\LibertyStories-ps2-fx`.
- `assets\`, `gtalcs\` e `modloader\` dentro desta pasta são **junctions NTFS** para
  `D:\Games\LibertyStories\...`. Trate como somente leitura: não apague nem sobrescreva
  saves (`gtalcs\userdata\`), `gtalcs\lcs.conf`, `controls.ini` ou arquivos do jogo.
- `GTALcs_1.14_LeTi.ipa` na raiz é um **hard link** para o arquivo em `D:\Games\LibertyStories`.
  Apagar/editar aqui afeta o original.
- Não compile enquanto `lcs.exe` estiver rodando. Não mate `LCSLauncher.exe` do usuário.
- Nunca faça commit de assets ou binários do jogo (ver `AGENTS.md`).
- Projetos de referência (somente leitura): `D:\Games\vcs-hd-world-impl` (documentação do
  VCS Recomp, em especial `docs/PERFORMANCE.md` e `docs/PARALELISMO_CPU_GPU.md`),
  `D:\Games\vcs-agent`, `D:\Games\vcs-agent-build`, e o repositório
  <https://github.com/willzmkv/gta-vcs-recomp>.

- **Git:** esta pasta é um clone de <https://github.com/willzmkv/gta-lcs-recomp> (`main`).
  Os poucos arquivos versionados em `gtalcs/` e `modloader/` (metadados de port) estão
  marcados `skip-worktree`, porque essas pastas são junctions para a instalação do usuário:
  o git nunca lê nem escreve através delas. Não remova essa marcação e não faça
  `git checkout`/`reset --hard` que toque nessas pastas.
- **Dependências:** todas estão dentro do repositório (`third_party/`: Dynarmic, Boost
  header-only, SDL3, ImGui, stb, glslang, volk, VMA, headers do Vulkan). Nunca aponte o CMake para pastas fora do repo.
- **Testes:** rode sempre com `LCS_HIDDEN_WINDOW=1` — o usuário não pode ver a janela
  (ver [DIAGNOSTICO.md](DIAGNOSTICO.md)).
- **Commits:** o usuário autorizou (2026-11-25) commits locais etapa por etapa, conforme o trabalho
  avança; mensagem em inglês terminando com `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`.
  `git push` só quando o usuário pedir. Para separar hunks de um arquivo sem `git add -p`
  (interativo não funciona aqui) use `git diff` → filtrar hunks → `git apply --cached`.
  Fale com o usuário em pt-BR, de forma concisa (ele pede economia de tokens).
- **Mods baixados** (`.asi` em `C:\Users\dejot\Downloads\...`) são dados não confiáveis: só
  análise estática (Ghidra, capstone, `tools/d3d9_shader_dump.py`) a partir de uma cópia em
  pasta própria dentro de `scratch/`; nunca executar nem carregar.
- `scratch/` (fora do git) é a área de trabalho: `scratch/re/re_lib.py` (capstone sobre o
  `libGame.so`: `func_range`, `dis`, `call_target`, `got_ref`, mapas GOT/PLT),
  `scratch/fv_out/fv_decomp.c` (FramerateVigilante descompilado), `scratch/lcs_texnames.txt`
  (4807 nomes de textura do LCS).

## 2. O que aconteceu nas últimas sessões

### 2.00 Sessão Claude Code de 2026-11-25 (mais recente)

Tudo abaixo está commitado localmente em `main` (de `5ab5e72` a `b83307e`, sem push). Duas rodadas
de retorno do usuário; a segunda pediu controles padrão GTA, sensação de velocidade, timers do HUD
em 21:9 e o save pelo CD.

**Rodada 3 (fim da tarde):**

- **Save pelo CD** dizia "missão ativa" fora de missão: o script do CD mantém o flag de missão
  levantado com o menu aberto; aberto pelo CD, o menu não checa mais esse flag.
- **Controles**: V/Select voltaram a trocar a câmera (o gancho 1b de `lcs_free_aim.cpp` faz
  `CycleCameraMode*JustDown` responder só ao Select — mover para o D-pad ↑ quebrou). Controle
  moderno no veículo estilo VCS: D-pad ←/→ olham para os lados (os dois = trás), L1 troca a rádio.
  Sub-missões (táxi, vigilante, bombeiro, ambulância) começam na buzina (H / L3), que também aperta
  L1 (`CPad::GetOddJobTrigger`). **Teclas editáveis** em Configurações → Controles.
- **Timers do HUD** 1,45× maiores (o elemento 48 escala fonte, linhas e barras) e rótulos numa
  coluna (Oswald).
- **Estrada com tracejados amarelos espalhados** (St Mark's 1197,-151): `tar_mix128hv`/`tar_mix256hv`
  têm faixas e rachaduras; saíram da lista branca do estocástico.
- **SpeedFX/blur**: o blur lateral PS2 ficou fraco depois da correção do campo de velocidade (antes
  o campo errado o deixava sempre no máximo). Agora 50→160 km/h, passo 3,74%, 6 amostras; o tremor
  age só nas listras do blur (centro parado) e o conjunto ficou ~10% mais forte (pedido).
- **Chuva acelerada**: `AddRain` no tique de 30 Hz e chance de rastro escalada pelo timestep.
- **Moto deslizando ao frear** (pedido aberto): `LCS_DIAG_DRIVE_BIKE` mediu frenagem reta estável
  em FPS alto (giro 0,7–2° contra 2–6° a 30 FPS); sem as correções de física ela gira 100°.
  Freando em curva gira ~3× mais em FPS alto (29° contra 11°), e a moto freia mais forte (para em
  1,1 s contra 1,7 s — a 30 FPS a roda traseira levanta, como o VCS documentou). Escalar os dois
  torques de direção (0x4dd558/0x4dd668) não mudou nada (revertido). Falta achar o termo.
- **Rodas**: o jogo pede REPEAT em todas as texturas de roda (`tyres`, `wheel_*`, ETC1), o decoder
  ETC1 está correto e a captura 4K lateral não mostrou costura clara — pedir print de perto.
- **SA**: o `gta-sa.exe` (Steam 3.0) não tem símbolos; a tabela do SpeedFX não foi extraída. O efeito
  segue o comportamento do SA (pós-processo, não câmera).

**Rodada 2 (tarde):**

- **Controles** (problema 20): controle físico passa por `InputSystem::remap_physical_pad` (SDL3 e
  XInput): no veículo (esquema moderno) só R2/L2 aceleram/freiam — Cross/Square não duplicam mais;
  L3 = buzina (a pé, agachar), R3 = olhar para trás (todos os esquemas); Select/View/Touchpad = câmera (o jogo só
  lê Select no `ProcessSlowMode` de debug; `CCamera::CamControl` troca a câmera no D-pad ↑).
  Teclado: LMB atira do veículo/moto, M abre o mapa, V (câmera) agora funciona, C olha para trás,
  Tab/2 = L1 também a pé. Tela de controles sem promessas falsas. Medido com `LCS_DIAG_PADMAP`.
  **Lacuna:** no esquema moderno do controle não há olhar lateral no carro (drive-by lateral):
  L2/R2 viraram acelerar/frear e L1 é missão secundária.
- **Física dos carros** (problema 21): `LCS_DIAG_DRIVE` mediu Kuruma 0–100 km/h em 4,8–5,2 s e
  frenagem 100→0 em 1,13–1,21 s / 15–17 m a 30, 60, ~70 FPS e simulando 240–800 FPS
  (`_TIMESCALE`), com e sem as correções de física: **não depende do FPS** (como no VCS: carro
  para em ~1,1 s). A falta de "sensação de velocidade" era de efeitos (abaixo).
- **Sensação de velocidade** (problema 22): o blur de velocidade PS2 lia a velocidade em `+0x78`
  (não é `m_vecMoveSpeed`; `+0x7c` é o id do modelo) → nunca seguia a velocidade; agora `+0x90`.
  `lcs_speed_cam.cpp`: FOV até +8° a 200 km/h (o LCS fica em 70°). A primeira versão tremia a
  **câmera 3D** (0,35°, 7–16 Hz) e o usuário achou forte/desconfortável (o carro mexia na tela e
  os trails PS2 borravam); refeito como o **SpeedFX do SA**: tremor em espaço de tela no composite
  PS2 (até 1/550 da altura, de 100 km/h, máx. a 180, sorteado 30×/s). Opção `camera.speed_fx`.
  O usuário instalou o GTA SA em `D:\SteamLibrary\steamapps\common\Grand Theft Auto San Andreas`
  (Steam 3.0, `gta-sa.exe` sem símbolos) para comparação — **só análise estática**; os valores
  exatos da tabela do SpeedFX não foram extraídos.
- **Timers do HUD em 21:9** (problema 23): o layout mobile põe timers/contadores (botão 48 do
  `GTouchscreen`) à esquerda do bloco do HUD (botão 25), entre as barras — com qualquer fonte.
  `place_hud_timers_below_hud` (main.cpp) os move para baixo das estrelas, alinhados à direita.
- **Save pelo CD** (problema 14): o pedido do script (`FrontEndMenuManager+0x17`) agora abre o menu
  global em SALVAR (gancho GOT 0x807f90); o pedido fica levantado até fechar.
- **Janela da safehouse** (problema 17): causa real = troca de prédio do jogo (exterior 936 →
  interior 2485 + vista 5043–5045); as listas em cache voltavam com o 936. Filtro de trocas no
  `rebuild_combined_chunk`, verificado com o slot 0 do usuário (`LCS_DIAG_LOAD_SLOT=0`,
  `LCS_DIAG_INTERIOR=1`). Depois ganhou trava: não filtra se faltar > 32 ids ou > 1/5 da célula.
- **Brilho nas docas** (825.96,-1105.81): A/B no rig — só o pipeline PS2 muda a parede (laranja/
  brilho da cor e radiosidade às 8h); estocástico, mips, color grading e HD World não alteram.
- **Mundo sumindo a 100+ km/h na chuva** (problema 24, screenshot do usuário 07:38): só entidades
  dinâmicas visíveis. **Não reproduzido** (rig: chuva, 5h, 125 km/h, com/sem efeitos; cruzeiro de
  3 ilhas sem nenhum disparo do filtro de trocas). Precisa de coordenadas (Ctrl+F3) do usuário.

**Rodada 1 (manhã):**

- **Mipmaps + filtro anisotrópico** (problema 12): cadeia gerada no worker, `display.aniso` ligado.
- **Save pelo CD travava** (problema 14): `shownLegalScreen` ficava 0 porque o menu principal ImGui
  pula a tela legal do mobile; com a flag 0 o frontend mostra "Ver o Mapa" + texto EULA e
  `CMenuManager::ProcessButtonPresses` (0x530664) ignora ↑/↓. `main.cpp` marca a flag em jogo.
  Verificado com `LCS_DIAG_SAVEMENU` (lista abre direto, ↓/↑ mudam a seleção, ESC volta). **Gravar
  um slot não foi testado** (o rig nunca confirma para não tocar nos saves do usuário).
- **Câmera do mouse puxava ao centro** (problema 15): `Process_FollowPed_SA` aplica mola de pitch
  (0x319978) e giro automático de yaw ao andar (0x31983c); dois desvios zeram esses termos quando
  o mouse comanda a câmera a pé (hook 8b de `lcs_free_aim.cpp`). Medido com `LCS_DIAG_MOUSECAM`.
- **Toni empurrava carros** (problema 16): a correção antiga (fator de massa × min(1, ts·0,6))
  era o próprio problema — 3,6 m em ~1,6 s a 30 FPS e 12 m a ~120 FPS; sem ela, 0,04 m a 30 FPS e
  7,7 m a ~115 FPS. Agora o fator é **dividido**: 0,006 m (30 FPS) e 0,034 m (~115 FPS).
  Também: o limite do impulso de roda travada (correção 3 de `lcs_physics_timing.cpp`) só vale com
  motorista (`m_pDriver`, `+0x248`); sem motorista volta o impulso do jogo.
- **Janela da safehouse preta** (problema 17): a primeira hipótese (regra de LOD em interiores)
  foi revertida; a causa real e a correção estão na rodada 2. Ficou daqui a reconstrução do chunk
  combinado quando o jogo muda visibilidade sem trocar o chunk (bit 15, estados de área, hora:
  `visibility_signature`), que cobre desligar/religar o HD World.
- **Sombras** (problema 18): shadow map 1024 → 4096 (`lcs_shadows.cpp`, `LCS_SHADOW_RES`) e o Poisson
  do `WorldPs.glsl` em 2 texels do novo mapa (reescrita de fonte GLSL no `RenderBridge`).
- **Toni flutuando em 1158.91,-218.89** (problema 19): mesmo z (19,33) com HD World 0 e 3 e regra
  LQ 0 e 1, nenhum `CObject` a 4 m: colisão estática do próprio jogo (provável bug do original).

### 2.0 Sessões Claude Code de 2026-11-24

Entregue e enviado ao GitHub (`main`), em ordem:

- Mundo: regra LQ da lista atual (LOD por cima do HD em Harwood) e regra de objetos grandes
  (guindastes de Portland desenhados até 30× o raio de colisão).
- Tempo/FPS: `CClouds::Update` e `CScrollBar::Update` (letreiros de LED) independentes de FPS;
  HUD e mensagens de rampage piscam a 30 FPS; empurrão Toni → carro escalado pelo timestep
  (`CPhysical::ApplyCollision`); sirene/buzina por tempo (FramerateVigilante `SirenTurnOnFix`).
- HUD: timers, contadores, título de missão e mensagens de serviço em Oswald; Pricedown HD
  (`fonts/Pricedown Bl.otf`, fora do git) só em "missão cumprida"/"wasted"; dinheiro e relógio
  ficam na fonte original (pedido do usuário). Log dos textos do HUD em `lcs_hudtext.log`.
- Gráficos: **texturas estocásticas** (SkyGfx Extended → D3D12; §5.1 item 3).
- RE: shaders do SkyGfx extraídos (`tools/d3d9_shader_dump.py`); FramerateVigilante III
  analisado no Ghidra (§5.1 item 4) — só a correção da sirene faltava no LCS.
- Auditoria de 30 Hz: tabela das 66 leituras de `m_FrameCounter` em
  [AUDITORIA_30HZ.md](AUDITORIA_30HZ.md) (correções ainda **não** aplicadas).

Commits de referência: `9ad94a5` (estocástico), `da1a2c9` (sirene + docs), `a69b46e`
(auditoria). A conversa terminou porque o CLI travou; nada ficou pela metade no código
(árvore limpa).

### 2.1 Sessão Antigravity/Gemini (2026-11-22/23)

A sessão anterior (agente Antigravity/Gemini, conversa `088c687b-2016-4cc4-a05d-a3e5e00467a7`,
de 2026-11-22 17:27 a 2026-11-23 14:48, horário local) recebeu este fluxo de pedidos do usuário:

1. Corrigir travamentos ao dirigir com o HD World ligado (crashes por corrida entre threads).
2. *"Ainda está acontecendo pop-in de postes, árvores, fachadas, cones e outros props."*
3. *"O desempenho ficou sofrível, ~25 FPS em algumas áreas. Queremos >100 FPS com tudo no
   máximo. Se isso significa skinning de GPU e CPU, vamos nessa."* Também: cidade vazia ao
   dirigir e sobreposição dos mapas LOD + HD.
4. *"Havia bastante stutter, o jogo saindo de 160 FPS para 60. Os carros ainda spawnam muito
   próximo. Em algumas áreas ainda há sobreposição LOD + HD."*

O usuário também autorizou explicitamente o uso máximo de paralelismo: ILP, pipelining,
superescalaridade, múltipla emissão, multithreading e multicore.

### O que foi entregue e está no código

| Área | Mudança | Arquivo |
|---|---|---|
| Crashes HD World | Serialização `ws_mtx` / `stream_mtx` / `tex_mgr_mtx` entre RenderThread, gGameTickThread e cUmdThread; `call_nested` preserva V0..V31/FPCR/FPSR | `src/game/lcs_world_hd.cpp`, `src/cpu/dynarmic_core.cpp` |
| Neblina | `fog.distance` / `fog.start`, `LcsDistance::adjust_fog_parameters` | `src/game/lcs_distance.cpp`, `src/graphics/render_bridge.cpp` |
| Sobreposição LOD + HD | `is_entity_lod_covered_by_hd` + varredura em `on_scan_world_post` — auditoria `Total LOD_AUDIT: 0` em `audit3.log` | `src/game/lcs_distance.cpp` |
| Spawn de carros perto | `RecordNodeIndexesInCircle` em 360° e mínimos de `CCarCtrl::GenerateOneRandomCar` elevados (100..185 m) — `Close spawns (<90m): 0` em `audit3.log` | `src/game/lcs_distance.cpp:1750-1759` |
| Render do mundo | Caminho nativo x64 para `BatchedWorld::C_WorldRenderManager::Render` e `C_DeferredBatchManager::Render` | `src/game/lcs_batched_fast.cpp` |
| **Thread única** | `requestEnableGameTickThread` desviado para o ramo "disable": lógica e render do jogo rodam em série na RenderThread (ver PERFORMANCE.md §4) | `src/game/lcs_distance.cpp:1761-1768` |
| Texturas | `upload_d3d12_texture_rgba8` sem cópia; decode PVRTC com shifts; push duplicado corrigido | `src/graphics/r_d3d12/d3d12_backend.cpp`, `src/graphics/render_bridge.cpp` |
| HD World | Eviction O(N); cache de 8 regiões em `is_readable_guest_ptr` (VirtualQuery 2..4 ms → ~0); `step_streaming` com orçamento 3/8 | `src/game/lcs_world_hd.cpp` |

### Onde travou

Depois do último checkpoint (14:21) o agente rodou a sonda `audit4` (`scratch/audit4.log`,
14:38) e começou a ler `d3d12_backend.cpp` / `render_bridge.cpp` para implementar o
pool de texturas. A última ação foi às 14:48 (leitura de código). **Nenhuma edição de
código foi feita depois do `audit4`.** A sessão parou sem resposta final ao usuário.

## 3. Estado atual do binário e do código

- `lcs.exe` (raiz, 2026-11-25, fim do dia) é um build **Release com LTO** com tudo da §2.00
  (rodadas 1 e 2); `tools/doctor.py` READY; cruzeiro escondido: `[VerifyDone]`, 2.284 de 6.690
  texturas com mips, `whd_swap_filter_skips=0`. O build de 2026-11-24 tinha tudo da §2.0; smoke test escondido (cruzeiro) passou: `Applied time-based siren toggle`,
  `[Stochastic] Whitelist: 87 names`, `Texture upload hooks installed: 2/2`, `[VerifyDone]`.
  A instrumentação temporária `TMP_*` continua compilada, mas só imprime com
  `LCS_DIAG_AUDIT=1`.
- Instrumentação temporária ainda presente (remover antes de entregar): ver lista completa
  em [DIAGNOSTICO.md §3](DIAGNOSTICO.md#3-instrumentação-temporária-ainda-no-código).
- `scratch/` tem ~430 arquivos (~1,7 GB): logs de auditoria, disassembly (`dis_*.txt`,
  `obj_*.txt`), capturas `cruise_*.bmp/png` e scripts. São artefatos do agente anterior; os
  mais úteis estão catalogados em DIAGNOSTICO.md §5. Podem ser apagados quando não forem
  mais necessários (o usuário decide).
- **Corrigido em 2026-11-24:** Dynarmic (antes `D:/Games/Lichii-nx2`) e SDL3 (antes
  `D:/Games/VCS Recomp`) agora são vendorizados em `third_party/` e compilados pelo
  `tools/build.py`. O Dynarmic passou do fork v7 do Eden para o upstream 6.7.0
  (azahar-emu), com um patch de reentrância documentado em `third_party/dynarmic/VENDORED.md`.
- **Corrigido em 2026-11-24:** a opção `ENABLE_LTO` do CMake existia mas não fazia nada —
  todo build "LTO" anterior era sem LTO. Agora liga `INTERPROCEDURAL_OPTIMIZATION` no `lcs`.
- `lcs.ini` atual do usuário: `world.hd_radius=3`, `view_distance=100`,
  `detail_distance=100`, `population_distance=100`, densidades 100, `vsync=0`, `fps=0`.

## 4. Problemas abertos (prioridade)

| # | Problema | Situação | Causa medida | Detalhe |
|---|---|---|---|---|
| 1 | Stutters ao dirigir (30..175 ms) | **Resolvido no rig (P1, 2026-11-24)** — pior quadro 92..270 → 44 ms, zero > 50 ms; falta confirmação do usuário em jogo | Decode PVRTC síncrono (~14 ms por Mpx, 1 thread) + `CreateCommittedResource` por textura (~0,75 ms cada) na RenderThread | PERFORMANCE.md §3.1 e §5 P1 |
| 2 | Hitch ao trocar de ilha (400..2300 ms) | **Reduzido 2026-12-27** no Linux (1.105 → 209 a 228 ms na ida, 421 → 190 a 192 ms na volta); meta de 50 ms aberta | `LoadBigBuildingsWhenNeeded` → `LoadLevel` + `LoadAllRequestedModels` síncronos + rajada de 224..850 texturas | PERFORMANCE.md §3.3 |
| 3 | FPS médio abaixo de 100 com tudo no máximo | **Aberto** | ~11 ms de código guest por quadro em uma única thread (lógica + render serializados) | PERFORMANCE.md §2 e §4 |
| 4 | Picos do HD World (`step` 68..79 ms; `rebuild` 2..7 ms) | **Tratado em 2026-12-16** (`4a0f578`): leitura em worker e uma reconstrução por quadro | Leitura/inflate/Fixup de células e reconstrução total do chunk combinado na thread do jogo | HD_WORLD.md §5 |
| 5 | Carros distantes presos em Shoreside (31 carros a 539..2129 m) | **Corrigido em 2026-12-16** (`6c07834`): remoção forçada além de 380 m, mesmo na tela | `PossiblyRemoveVehicle` (0x3b4eb0) não apaga veículo "na tela" — com frustum estendido a 3200 m, quase tudo está na tela | HD_WORLD.md §6 |
| 6 | LQ de célula vizinha por cima do detalhe perto do jogador (carros "afundados" no chão, Harwood 1147,41) | **Corrigido 2026-11-24** — `LCS_WHD_LQ_RULE=1` (padrão): o LQ que a lista da célula atual omite e cobre com o próprio detalhe sai também das listas vizinhas | O LQ 4756 (r 116 m) estava em 66 listas vizinhas e não na atual | A regra com todas as listas (`=2`) abriu buracos na Red Light District; LQ vizinho × detalhe vizinho ao longe continua sobreposto |
| 7 | Spawn de carro | Janela de spawn mais larga esvaziou as ruas: **revertida** aos valores do jogo (185/380) | Janela de aceitação de `GenerateOneRandomCar` [130,190]×f | Confirmar com o usuário em jogo |
| 8 | Nuvens e letreiros de LED acelerados em FPS alto | **Corrigido 2026-11-24** — `CClouds::Update` reescrito com timestep (medido com `LCS_DIAG_CLOUDS`); `CScrollBar::Update` a 30 Hz | Termos por quadro calibrados para 30 FPS | `src/game/lcs_physics_timing.cpp` |
| 10 | Repetição visível das texturas de chão | **Feito 2026-11-24** — texturas estocásticas (opção `graphics.stochastic_textures`, padrão 1) | — | Falta o usuário avaliar em jogo os modos 1 (SkyGfx) e 2 (contraste preservado) |
| 11 | Sirene não liga com toque rápido em FPS alto | **Corrigido 2026-11-24** — toque < 233 ms alterna, segurar toca a buzina | Histórico de 8 quadros em `CAutomobile::ProcessControl` | Falta teste do usuário num carro de polícia |
| 12 | Texturas de chão cintilam ao longe | **Corrigido 2026-11-25** — mipmaps + filtro anisotrópico (`display.aniso`, padrão 16) | Backend D3D12 sem mipmaps e sampler com `MaxAnisotropy = 1` (a opção do menu não fazia nada) | Cadeia gerada no worker a partir do nível 0 só nas texturas que o jogo amostra com filtro `*_MIPMAP_*` (~⅓); `LCS_MIPMAPS=0` / `LCS_ANISO=n` para A/B |
| 13 | Tarefas "a cada N quadros" rodam FPS/30 vezes mais (spawn, IA, garagens, canhão d'água, lança-chamas, partículas) | **Feito em 2026-12-16** (`85524cd`, `d17537f`): 54 de 54 pontos; os scripts das missões a 30 Hz são opcionais (`LCS_SCRIPTS_30HZ=1`) | 66 leituras de `CTimer::m_FrameCounter` | [AUDITORIA_30HZ.md](AUDITORIA_30HZ.md): stub por site com gate no tique de 30 Hz |
| 14 | Save pelo CD trava ("Ver o Mapa" + EULA, lista sem navegação) e abre a tela antiga | **Corrigido 2026-11-25** — o CD abre o menu global em SALVAR (`LCS_SAVE_MENU=0` = tela antiga) | `shownLegalScreen` = 0 (menu ImGui pula a tela legal) bloqueia ↑/↓ no frontend | Falta o usuário gravar um slot de verdade pelo CD |
| 15 | Câmera do mouse puxa ao centro / trava | **Corrigido 2026-11-25** (mola e giro automático) | `Process_FollowPed_SA` é a câmera de console | "Travando no chão/paredes": reavaliar com o usuário |
| 16 | Toni empurra carros | **Corrigido 2026-11-25** (medido) | Correção antiga invertida | `LCS_DIAG_PUSH` |
| 17 | Janela da safehouse preta com HD World | **Corrigido 2026-11-25** (verificado com o slot 0 do usuário no rig) | Troca de prédio do jogo (936 → 2485) desfeita pelas listas em cache | Filtro de trocas com trava (`LCS_WHD_SWAP_FILTER`, `LCS_WHD_SWAP_LOG`) |
| 18 | Sombras de baixa qualidade | **Melhorado 2026-11-25** (4096) | Shadow map 1024 | `graphics.ipad_shadows` liga e desliga as sombras dinâmicas do jogo (`lcs_shadows.cpp`) |
| 19 | Toni flutua em 1158.91,-218.89 | **Provável bug do jogo** | Colisão estática; igual sem HD World | — |
| 20 | Controles: entradas duplicadas no controle, L3/R3 mortos, teclas "mapeadas" sem função | **Corrigido 2026-11-25** (`LCS_DIAG_PADMAP`) | Layout mobile + esquema moderno somados; Select não troca câmera no LCS | Falta drive-by lateral no esquema moderno do controle |
| 21 | Carros freiam pouco / sem sensação de velocidade em FPS alto | **Medido 2026-11-25: física igual em qualquer FPS** | — | `LCS_DIAG_DRIVE` (+ `_TIMESCALE` para 240+ FPS) |
| 22 | Sem efeito de alta velocidade (SA/VCS) | **Feito 2026-11-25, refeito após retorno** | Blur PS2 lia o campo errado; o LCS não tem FOV/tremor por velocidade | `camera.speed_fx`; usuário avaliar o tremor em espaço de tela |
| 23 | Timers/contadores (Oswald) mal posicionados em 21:9 | **Corrigido 2026-11-25** | Posição do layout mobile (botão 48 ao lado do 25) | `LCS_HUD_TIMERS=0` volta ao mobile |
| 24 | Mundo e carro do jogador somem em alta velocidade em telas 21:9 | **Corrigido 2026-12-24** (reproduzido e conferido em 3818×1492 e 1920×810, janela oculta, D3D12 e Vulkan; tela cheia real em 3840×1620 não testada) | `Display::C_Frustum::Configure` calcula o ângulo horizontal como ângulo vertical × proporção; passando de 90° o cosseno fica negativo e o teste de esfera descarta tudo que está perto. Em 21:9 basta FOV de 76°, que o efeito de velocidade ultrapassa; em 16:9 seriam 101° | Correção em `lcs_distance.cpp` (`kPatchFrustumSideRva`); reproduzir sempre em 21:9, nunca só em 16:9 |
| 25 | Costura nas rodas dos carros (alguns pixels onde a textura repete) | **Corrigido em 2026-12-01** (`c22f3c6`, `82f554c`) e 2026-12-24 (`ae259ab`, `044fb80`) | Texturas ETC1 com REPEAT pedido pelo jogo; decoder ETC1 ok | Pedir print de perto ao usuário (`LCS_DIAG_DRIVE_SIDESHOT` + 4K para comparar) |
| 27 | Moto desliza/gira ao frear em FPS alto | **Encerrado**: a aderência e o giro foram corrigidos em 2026-12-01 (`45cdd89`), e o usuário não percebeu mais o defeito | Frenagem reta ok; em curva gira ~3× mais | `LCS_DIAG_DRIVE_BIKE` + `_STEER`; próximos candidatos: termos de `CVehicle::ProcessBikeWheel` e as forças sem timestep em 0x4db888 / 0x4dec9c / 0x4ded34 / 0x4deeb8 |
| 28 | Gotas de chuva na tela não aparecem | **Feito em 2026-12-16** (`5d1315c`) | — | `CWeather::AddRain` / partículas 2D; investigar se o render as recebe |
| 29 | Estrada com tracejados amarelos espalhados | **Corrigido 2026-11-25** | `tar_mix*` no estocástico | — |
| 30 | Modelos piscam em alta velocidade (postes, hidrantes, grevistas do porto) | **Corrigido 2026-12-24** (3840×1620, janela oculta, quatro ruas a 45 m/s, D3D12 e Vulkan: nenhum objeto, carro, pedestre ou prédio ausente até 250 m, fora o que as zonas de visibilidade do jogo escondem; acima de 600 m, uma perda de 3 quadros) | Esferas de visibilidade das células vizinhas deslocadas por engano; lista de entidades visíveis montada para uma tela mais estreita que 21:9; célula recarregada saía da lista; na divisa entre células, as versões de baixo detalhe dos prédios ligavam e desligavam a cada quadro | `LCS_DIAG_FLICKER=1` com `LCS_DIAG_DRIVE_FLY_ROAD`; `LCS_WHD_SPHERE_SHIFT=1` volta ao antigo |
| 26 | "Brilho estranho" nas docas (825.96,-1105.81) | **Analisado** | Tom laranja/brilho vem do pipeline PS2 (cor + radiosidade da manhã) | Usuário comparar com o pipeline PS2 desligado |
| 9 | Fonte antiga nos timers/contadores do HUD (Timer / Level / Sale) e títulos de missão | **Corrigido 2026-11-24** (Oswald; Pricedown HD só nas mensagens grandes — dinheiro e relógio ficam na fonte original, a pedido do usuário) | Saem por `CHud::DrawAfterFade` (RAs 0x484aac/bc4/c3c/e7c/f54/4851ac), estilo de fonte 1 como o resto | Com o F3 aberto, `lcs_hudtext.log` registra o RA de cada texto |

## 5. Próximos passos recomendados

**Para o próximo agente (2026-11-25, fim do dia):** pedir ao usuário para testar em jogo os itens
14 e 17–23 e para mandar Ctrl+F3 de onde o mundo some (24). Pendências da rodada: drive-by lateral
no esquema moderno do controle, costura das rodas (25), valores exatos do SpeedFX do SA (o exe
Steam 3.0 não tem símbolos). Depois, a fila da §5.1. Ordem sugerida:

1. ~~**Mipmaps**~~ (feito 2026-11-25).
2. **Correção de 30 Hz por site** seguindo [AUDITORIA_30HZ.md](AUDITORIA_30HZ.md), começando
   pelos de jogabilidade (`CCarCtrl::GenerateOneRandomCar`, `RemoveCarsIfThePoolGetsFull`,
   `CPopulation::RemovePedsIfThePoolGetsFull`, `CGarage(s)::Update`, `CWaterCannon`,
   `CShotInfo`, `CCarAI::UpdateCarAI`, `CPed::ScanForThreats`, partículas de dano). Conferir à
   mão o alvo SKIP e a vivacidade do registro em cada site; testar com o rig.
3. Avaliar `CTheScripts::Process` a 30 Hz fixo (loops `WAIT 0` das missões).
4. Pendências que dependem do usuário: avaliar o estocástico, testar a sirene e o empurrão
   Toni → carro, olhar a janela da safehouse com o HD World em raio 0, detalhar a "tela cinza"
   do primeiro load.
5. P1 restante (decode SIMD, BC/GPU, liberação assíncrona de VRAM) e troca de ilha.

A lista abaixo é a ordem antiga (desempenho), ainda válida para o P1–P3: Detalhes técnicos e metas em
[PERFORMANCE.md §5](PERFORMANCE.md#5-plano-de-paralelismo-e-otimização).

1. **Baseline limpo.** Build Release (`python tools/build.py`), rodar cruzeiro com
   `LCS_DIAG_AUDIT=1` e guardar o log como referência. Comparar com `audit4.log` (build quick).
2. ~~**Pipeline de texturas fora da thread crítica (P1).**~~ Etapa 1 feita em 2026-11-24
   (workers, cache, pool de recursos). Restam: decode SIMD, BC1/BC3 ou decode na GPU,
   destruição assíncrona, orçamento de upload. Medir também a troca de ilha (problema 2) com
   uma rota que atravesse ilhas.
3. **HD World assíncrono (P2).** Leitura + inflate das células em worker; reconstrução
   incremental do chunk combinado. Ataca o problema 4.
4. **Despawn de veículos distantes (P2).** Forçar remoção de carros aleatórios/não-missão
   além de ~380 m mesmo "na tela". Ataca o problema 5.
5. **Custo estável por quadro (P3).** Reavaliar a decisão de thread única
   (PERFORMANCE.md §4); nativizar os pontos quentes (`CWorld::Process` /
   `UpdateDistanceFade`, `ScanWorld`, matrizes de ossos); testar flags *unsafe* de FP do
   Dynarmic.
6. **Limpeza e entrega.** Remover todo `TMP_*` / `LCS_DIAG_AUDIT`, build Release,
   `python tools/doctor.py`, cruzeiro limpo, inspecionar capturas, informar o usuário em pt-BR.

### 5.1 Fila do usuário (2026-11-24, nesta ordem)

1. **Fechar o que está aberto:** guindaste com pop-in ao longe; exterior preto pela janela da
   safehouse (interior, não verificado); tela cinza no primeiro load; travada ~1,6 s na troca de
   ilha; resto do P1 (decode SIMD, BC/GPU, liberação assíncrona de VRAM).
2. **Auditoria de 30 Hz** ("todos os timers internos e todas as funções das missões, uma por
   uma"), no espírito do FramerateVigilante do GTA III (o `.ini` dele só tem `FPSlimit`; o
   `.asi` não traz descrições — a lista sai do nosso RE). Já feito: `CClouds::Update`,
   `CScrollBar::Update` (`src/game/lcs_physics_timing.cpp`). Pontos levantados:
   - **Física:** o Toni empurra carros correndo (impulso ped→veículo aplicado por quadro).
     Investigar `CPhysical::ApplyCollision` / `ProcessCollision` no caso ped × veículo.
   - **Piscar por contador de quadros:** `CTimer::m_FrameCounter` (GOT `0x7f96c0`) é lido por
     `CHud::Draw` (8 vezes: 0x47f5b0, 0x47f608, 0x47f630, 0x47f740, 0x4801c0, 0x4801d8, 0x480b68,
     0x4810f8), `CPed::PreRender`, `CWorld::Process`, `CDarkel::DrawMessages`,
     `CRenderer::ScanBigBuildingList`. Não redirecionar o GOT inteiro (quem incrementa pode usar o
     mesmo slot); trocar as leituras de cada site por um contador de 30 Hz.
   - **Feito:** HUD e mensagens de rampage piscam no ritmo de 30 FPS (wrappers no GOT de
     `CHud::Draw` e `CDarkel::DrawMessages` trocam `m_FrameCounter` por `ms * 3 / 100` durante a
     chamada); empurrão ped → veículo (`CPhysical::ApplyCollision`, stub em +0x34e604 escala o
     fator de massa do ped por `min(1, timestep * 0.6)`; `LCS_PED_PUSH_FIX=0` desliga) — falta o
     usuário confirmar em jogo.
   - **Leitores de `m_FrameCounter` (46 funções):** `CHud::Draw` 8 (feito), `CCarAI::UpdateCarAI`
     3, `CCarCtrl::GenerateOneRandomCar` 3, `CAutomobile::AddDamagedVehicleParticles` 3,
     `CBoat::ProcessControl` 3, `CGarage::Update` 2, `CAutomobile::ProcessControl` 2,
     `CBike::AddDamagedVehicleParticles` 2, `CPlane::ProcessControl` 2, `CExplosion::Update` 2,
     e 1 cada: `CCamera::Process`, `CPlayerInfo::Process`, `CRenderer::ScanBigBuildingList`,
     `CTimeCycle::Update`, `CTimer::Update`, `CWorld::Process`,
     `CCarCtrl::RemoveCarsIfThePoolGetsFull`, `CDarkel::DrawMessages` (feito), `CGarages::Update`,
     `CRoadBlocks::GenerateRoadBlocks`, `CCopPed::ProcessControl`, `CPed::ScanForThreats`,
     `CPed::ProcessControl`, `CPed::Flee`, `CPed::PlayFootSteps`, `CPed::SetGetUp`,
     `CPed::PreRender`, `CPed::Seek`, `CPed::SetCarJack`, `CPlayerPed::ProcessControl`,
     `CPopulation::RemovePedsIfThePoolGetsFull`, `CRubbish::Update`, `CRubbish::StirUp`,
     `CWaterCannon::Update_OncePerFrame`, `CWeather::Update`, `CCullZones::Update`,
     `CAutomobile::ProcessBuoyancy`, `CAutomobile::AddWheelDirtAndWater`,
     `CBike::AddWheelDirtAndWater`, `CHeli::ProcessControl`, `CPlane::TestRocketCollision`,
     `CTrain::ProcessControl`, `CFerry::ProcessControl`, `CShotInfo::Update`,
     `CWeapon::FireInstantHit`, `CWeapon::FireInstantHitFromCar`. Pisca (teste de bit) → contador
     de 30 Hz; tarefa "a cada N quadros" (`(fc & 7) == k`) → um contador de 30 Hz **não** reduz a
     frequência (o valor dura vários quadros): é preciso só rodar nos quadros de tique de 30 Hz.
     **Tabela por site (66 leituras) e desenho da correção: `docs/AUDITORIA_30HZ.md`.**
   - **Scripts de missão:** loops `WAIT 0` com incrementos por iteração rodam por quadro. Ideia
     a avaliar: `CTheScripts::Process` a 30 Hz fixo, acumulando o timestep (os TIMERA/B seguem
     corretos), em vez de corrigir missão por missão.
   - Ferramentas: `scratch/re/re_lib.py` (capstone; `func_range`, `dis`, `call_target`,
     `got_ref`, mapas GOT/PLT) — fora do git.
3. **Shader estocástico** das texturas de repetição (SkyGfx Extended, em
   `C:\Users\dejot\Downloads\SA_-_SkyGfx_Extended\SkyGfx`; referência
   <https://www.mixmods.com.br/2022/03/shader-stochastic-gta-sa/>) portado para o backend D3D12,
   com opção no `lcs.ini`/menu. Levantado: no SkyGfx o shader está compilado dentro do
   `skygfx.asi` (sem fonte) e só vale para texturas marcadas `stochastic=` nos arquivos texdb
   (`stochasticTexturing=1` no `skygfx1.ini`: "grass, concrete etc"). Plano: implementar a técnica
   conhecida (grade triangular/hex-tiling: 3 amostras com deslocamento pseudoaleatório por vértice
   da grade, pesos baricêntricos, `SampleGrad` com as derivadas do UV original, mistura que
   preserva o contraste usando a média da textura) no pixel shader do mundo no D3D12, ligada por
   textura a partir de uma lista branca por nome (texdb próprio em `modloader`/`fonts`-like), nunca
   em tudo (quebraria faixas de rua, letreiros e decalques).
   **RE feito (2026-11-24):** `python tools/d3d9_shader_dump.py <skygfx.asi> <pasta>` extrai os 66
   shaders D3D9 (2.x) do `.asi` e desmonta com `D3DDisassemble` (sem Ghidra). Candidatos:
   `sh_056` (3 amostras), `sh_058` (6), `sh_060` (4). Algoritmo do `sh_056` (Heitz/Unity, grade
   triangular): `uv' = uv * 1.2`; `g = uv' * 2*sqrt(3)`; `skew = (g.x, -0.57735*g.x + 1.1547*g.y)`;
   vértices/pesos do triângulo pelo `frac(skew)` (`temp.z = 1 - x - y`, troca se negativo);
   `hash(v) = frac(sin((dot(v,(127.1,311.7)), dot(v,(269.5,183.3)))) * 43758.5453)`; três
   `texldd` em `uv' + hash(v_i)` com `ddx/ddy(uv')`, somados pelos pesos (conferir no fim do
   `sh_056` se há correção de contraste). Lista branca do SA: `SkyGfx/models/texdb.txt` (307
   `stochastic=1`); para o LCS montar uma lista própria por nome de textura.
   **Feito (2026-11-24):** o fim do `sh_056` não corrige contraste (mistura linear × cor do
   vértice). `src/game/lcs_stochastic.cpp` intercepta `uploadPVRTexture`/`uploadPNGTexture` (GOT
   `0x809ec0`/`0x809eb8`; `lglTexture`: id GL em `+4`, caminho `std::string` em `+0x40`, ex.
   `Textures_ETC_LOD/<txd>/<nome>.pvr`) e marca o id GL quando o nome está na lista branca (87
   nomes: o cruzamento com o `texdb.txt` do SkyGfx + variantes de tamanho/LOD + chão/rocha/asfalto
   uniformes; `stochastic_textures.txt` ao lado do `lcs.exe` acrescenta nomes, `-nome` remove). O
   backend D3D12 põe por draw em `pc_color_grade.w` a máscara (bit i = `t<i>` marcada, bit 2 =
   pesos aguçados) e o tradutor GLSL→HLSL troca `texture2D` por um helper por sampler; `t0`/`t1`
   usam `lcs_sample_sto` (3× `SampleGrad`, grade triangular, sem a escala 1,2× do SkyGfx para não
   mudar o tamanho do detalhe). Opção `graphics.stochastic_textures` (0/1/2, padrão 1) no menu
   Gráficos. Verificado em A/B no cruzeiro (asfalto muda, sem costuras; faixas intactas).
   **Mipmaps (feito 2026-11-25):** `build_mip_chain` (`texture_pipeline.cpp`) gera a cadeia a partir
   do nível 0 decodificado (box 2×2; cor ponderada por alpha; recortes preservam a cobertura do
   alpha test) — mais barato que decodificar os níveis PVRTC do jogo (`level != 0` continua
   ignorado). Só para texturas com `GL_TEXTURE_MIN_FILTER` `*_MIPMAP_*` no upload do nível 0
   (`uploadPVRTexture` troca `GL_LINEAR` por `GL_LINEAR_MIPMAP_NEAREST` quando o PVR tem mips).
   Draws cuja textura principal tem mips usam as tabelas anisotrópicas (5 conjuntos fixos no heap
   de samplers). Cruzeiro: 2.170 de 6.577 texturas com mips, +1,06 s de CPU nos workers (decode
   9,9 s), pior quadro igual.
4. **FramerateVigilante por RE (feito 2026-11-24):** Ghidra headless (`D:\ghidra_12.2_PUBLIC`,
   `tools/ghidra/ExportDecomp.java`) + varredura capstone. O FV III tem só 4 correções (o código
   é MIT, <https://github.com/GTAmodding/FramerateVigilante>, e confirmou o RE): (1) limite de FPS
   (`RsGlobal.maxFPS` `0x8F4374` e byte `0x584C78`) e refresh rate — não se aplicam; (2)
   `0x5512D2` "CarWheelOnRailsSpinFix" (`fmul` × `ms_fTimeStep/1.6667`) — no LCS o carro "on
   rails" já usa `CVehicle::ProcessWheelRotation`, que multiplica pelo timestep; (3)
   `0x5515ED`/`0x551600` "CarSlowDownSpeedFix" (`fWheelFriction` 0.9 × timestep/1.6667 em
   `CVehicle::ProcessWheel`) — já coberto pela resistência de rolagem do
   `lcs_physics_timing.cpp`; (4) `0x534092` "SirenTurnOnFix" (toque < 150 ms) — o LCS tem a mesma
   lógica com histórico de 8 quadros (`Pads+0xa6`, índice `+0xae`; toque < 7 quadros alterna
   `m_bSirenOrAlarm` `+0x331`, segurar 8 quadros liga a buzina `+0x32c`): **portado** como
   decisão por relógio (233 ms = 7 quadros a 30 FPS) no stub em `+0x4cba3c`
   (`LCS_SIREN_TAP_FIX=0` desliga); falta o usuário testar num carro de polícia.

### 5.1.1 Pendências de mapa — estado

- **Guindaste (1130,-224 → 1129,-246, olhando ao norte):** os guindastes de Portland
  (`cranebasea/b` 170 m, `cranetop*` 299 m, `doc_crane_*`, sem LOD) ganham a regra de objetos
  grandes (`large_object_far`). No rig a pé o guindaste aparece nos dois pontos, com e sem a
  regra e na ordem longe → perto: o pop-in do usuário (de carro) não foi reproduzido.
- **Janela da safehouse (1139.84,-242.33,23.06, área 1):** o rig não entra no interior (forçar
  `currArea` deixa o jogador cair no beco). Pedido ao usuário: olhar a janela com o HD World em
  raio 0 — se aparecer o exterior, o bug é nosso (`area_allows_instance`); se ficar preto, é o
  comportamento do jogo.

### 5.2 Feito em 2026-11-24 (fim do dia)

- HUD: timers, contadores (inclusive de barra), título de missão e mensagens de serviço em
  Oswald, na posição/alinhamento/escala/cor do jogo (`src/game/lcs_subtitles.cpp`,
  `classify_hud_ra`). Endereços achados com `LCS_DIAG_HUDTIMER` + `LCS_DIAG_HUDTEXT`.
- Pricedown HD (`fonts/Pricedown Bl.otf`, fora do git por licença não verificada) só em "missão
  cumprida" e "wasted/busted". **O HUD em si (dinheiro, relógio) fica na fonte original** — o
  usuário pediu (commit revertido 19658f6). Sem a fonte, volta o bitmap do jogo.
- HD World: regra LQ da lista atual (padrão), nuvens e letreiros de LED independentes de FPS.

## 6. Pergunta pendente do usuário

O usuário perguntou: *"É possível que no final do projeto estejamos com uma versão quase
decompilada do jogo?"* A resposta não chegou a ser dada. Resposta correta: **não por este
caminho.** A arquitetura é híbrida — o `libGame.so` original roda sem modificação estrutural
num JIT ARM64→x64 (Dynarmic), e só as partes quentes ou problemáticas são interceptadas e
reimplementadas em C++ nativo (render, streaming, texturas). Cada função nativizada reduz a
fatia executada no JIT, mas a maior parte da lógica (scripts, IA, física, missões) continua
sendo o binário original. Uma decompilação completa seria um projeto à parte (do tipo
re3/reVC), não um subproduto deste.
