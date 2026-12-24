# Auditoria de lançamento — 2026-12-23

Estado do port no Windows e no Linux, o que falta para a primeira versão pública e o plano.
Base: branch local `feature/vulkan`, sem push. Segunda versão, revista depois de uma crítica independente.
Entra como fato só o que foi medido ou lido no código; o resto está marcado como **não verificado**.

> **Decisão do usuário (23/12):** não se distribui um `lcs.exe` pronto. O launcher recebe os arquivos de Android e de
> iPad do jogador e faz a compilação completa no PC dele. A arte do launcher é do usuário, feita por fã, e vai no
> pacote. As seções 1, 4.1 e 8 foram atualizadas; o que já foi corrigido está marcado na seção 4.

**A inspeção foi ampla, mas não linha a linha.** Os arquivos que não foram lidos por inteiro estão na seção 9.

## 1. Veredito

O jogo e o produto em volta dele estão prontos para um **alfa público no Windows**, faltando os testes que só outra
máquina responde:

1. Instalação das ferramentas da Microsoft num Windows limpo (o launcher baixa e abre o instalador; nunca foi
   executado até o fim).
2. NVIDIA, Intel e Windows 10.
3. Uma hora de jogo real, em tela cheia, em cada API gráfica.
4. Os cinco fechamentos de 18/12 continuam sem causa confirmada.

O Linux sai depois.

## 2. O que foi feito nesta sessão

| Commit | Mudança | Como foi verificado |
|---|---|---|
| `165d165` | Port Linux do notebook trazido para o branch | compila no Ubuntu 24.04 e roda o benchmark |
| `3c894f5` | HD World não refaz a lista combinada durante a troca de ilha | 6 voltas pelas ilhas sem disparar a proteção |
| `2edaa58`, `14f554a` | Relatório de falha: pilha, minidump, registradores do jogo, versão; `.pdb` e `.map` com o nome das funções | falha em DLL do sistema, falha nossa, `abort` e exceção C++ provocadas no Windows |
| `7a1dc00` | Benchmark com voltas repetidas | usado aqui |
| `f9100e9` | glslang, volk, VMA e headers do Vulkan em `third_party/` | — |
| `c7adc55` | Renderizador Vulkan 1.3 no mesmo executável | seção 3 |
| `6f0037d` | Include que quebrava a compilação no Linux | compilado |
| `45c2a68` | Corrida de escrita com a janela minimizada | validação de sincronização |
| `915e84a` | Descriptor sets mantidos entre quadros | validação, 6 voltas |
| `46e0753` | Escolha Direct3D 12 / Vulkan no jogo e no launcher | `lcs.ini` e volta ao D3D12 testados |
| `perf(vulkan)` final | Cache de pipelines gravado durante o jogo | jogo encerrado à força, cache no disco |
| `c74ec44` | Buffer liberado não deixa descriptor set velho; aviso de GPU perdida | GPU perdida simulada; o defeito do buffer não foi reproduzido |

## 3. Vulkan

### Verificado (Windows, RX 7700 XT, janela oculta)

- 0 erros de validação, com sincronização, em benchmark, redimensionamento e altura zero. Uma barreira removida de
  propósito gerou 30 erros, ou seja, a checagem funciona.
- 133 de 133 shaders aprovados pelo `spirv-val`.
- Mesma imagem do D3D12 em jogo, menus, mapa, cutscene, chuva, desfoque, vídeo de abertura e miniaturas de save.
- 6 voltas pelas ilhas: saída 0, memória privada entre 4,5 e 5,1 GB, sem tendência de alta.
- Sem driver Vulkan, o jogo abre em D3D12.

### Desempenho (sem limite de FPS, uma execução de cada)

| Resolução | API | FPS médio | 1% low | p99 | Uso da GPU |
|---|---|---|---|---|---|
| 1280×720 | D3D12 | 125,1 | 75,5 | 13,25 ms | — |
| 1280×720 | Vulkan | 118,3 | 77,2 | 12,95 ms | — |
| 3818×1492 | D3D12 | 122,7 | 73,8 | 13,55 ms | 17,8% |
| 3818×1492 | Vulkan | 116,8 | 76,6 | 13,05 ms | 14,0% |

- O Vulkan ficou cerca de 5% atrás na média nas duas medições (118,3 ÷ 125,1 = 0,946; 116,8 ÷ 122,7 = 0,952) e um
  pouco à frente nos piores quadros. É uma execução de cada, mas a direção se repetiu.
- A GPU trabalha a menos de 20%: neste PC o limite é a CPU, e trocar de API não aumenta o FPS.
- **Sua meta de mais de 100 FPS sustentados é atingida na média, não no 1% low** (73,8 a 77,2).

Por isso o D3D12 continua padrão e o Vulkan aparece nos menus como experimental.

### O que falta para o Vulkan ser excelente

| Falta | Efeito |
|---|---|
| Rodar em NVIDIA, Intel e Windows 10 | suporte de fato desconhecido |
| Janela visível, tela cheia, VRR | nunca testados por mim (testes só com janela oculta) |
| Latência com V-Sync (`VK_KHR_present_wait`) | o D3D12 usa espera própria; o Vulkan, só uma fence. Não medido |
| Atualização da fonte do menu (`vkQueueWaitIdle` no backend do ImGui) | possível engasgo quando surgem letras novas |
| Memória residente 465 MB maior que no D3D12 (2163 − 1698) | causa não encontrada |

No Linux (WSL, Vulkan por software) o benchmark termina com saída 0 e imagem equivalente. O asfalto distante sai
mais borrado; a hipótese é o driver por software, a confirmar no notebook.

## 4. Achados

### 4.1 Bloqueavam o lançamento

| # | Achado | Situação |
|---|---|---|
| 1 | O launcher chamava `setup_vs.py`, que não existia, e no Linux uma opção que o `build.py` não tinha | corrigido; a instalação real do compilador não foi testada |
| 2 | `lcs.exe` dependia de DLLs do Visual C++ e do Media Foundation | corrigido: nenhuma dessas DLLs é exigida |
| 3 | O launcher dependia do Python do sistema | corrigido: o pacote leva um |
| 4 | Botões chamavam `backup.py`, `report.py`, `update.py` e `build_dir.py`, inexistentes | corrigido |
| 5 | O launcher podia abrir a pasta do projeto do Vice City | corrigido |
| 6 | `libGame.so` não era conferido | corrigido: outra versão é recusada, com mensagem |
| 7 | Falhas ao abrir eram mudas | corrigido: mensagem em português ou inglês |
| 8 | Pasta sem permissão de escrita | corrigido: o jogo avisa e não abre |
| 9 | Dez opções sem efeito | todas funcionam: volume, música, pular abertura, mods, MSAA, resolução interna, proporção, layout do HUD e câmera livre (F6) |
| 10 | Arte do launcher | não é bloqueio: é do usuário, feita por fã |
| 11 | Licenças das bibliotecas | corrigido: `THIRD_PARTY_LICENSES.txt` vai no pacote. O código da versão precisa estar público (GPLv3) |
| 12 | Fechamentos de 18/12 (`abort` em `ucrtbase.dll`) | causa não confirmada |
| 13 | Detector de "mundo sumindo" sempre ligado | corrigido: só com `LCS_DIAG_WORLDDROP=1` |

Achado depois: **travamento ao carregar um save**, intermitente. O carregador de texturas do próprio jogo guarda os
nomes dos arquivos numa área única, usada por duas threads sem trava; uma abria o arquivo da outra, e um `.pvr` lido
como `.png` terminava em laço infinito (`longjmp` não estava implementado). Corrigido em `lcs_texture_loader.cpp`.

### 4.2 Robustez

Corrigidos: `rename` por cima de um save (três gravações no mesmo slot e recarga testadas), `fopen` em modo binário,
perda da placa de vídeo no D3D12 (simulada), limites do carregador de ELF, `printf` do jogo com números reais, barra de
carregamento, e a parada 5 do benchmark, que ficava dentro da água.

### 4.3 Só no Linux

- Corrigidos no código: o jogo acha a própria pasta; os endereços fixos não substituem memória em uso; o teste do
  botão do mouse num evento de teclado saiu.
- Vídeos dependem do `ffmpeg` instalado (`tools/build.py --check-deps` avisa).
- Estouro de pilha fora da thread principal não gera relatório.
- Corrigido: o AppImage leva o launcher e o código do port, nunca o `lcs` (`tools/build_appimage.py`, chamado pelo
  `release.py`), e o `update.py` tem `install`. No notebook (CachyOS, Radeon integrada) o AppImage extraiu, compilou e
  rodou o benchmark com janela escondida; no Ubuntu 24.04 (WSL) passou no autoteste.
- Corrigido: Inter e Oswald, que vão no pacote, só eram usadas se estivessem instaladas no sistema (também no Windows).
- O trabalho do notebook segue **sem commit** (47 entradas no `git status`): se o disco falhar, some.

### 4.4 Manutenção

- `main.cpp` tem 5811 linhas, a maior parte em uma função; `d3d12_backend.cpp`, 5802.
- 133 variáveis `LCS_*` em 179 leituras. 11 alvos de teste, nenhum abre o jogo. Não há CI.
- `HANDOFF.md` é de 2026-11-25.

## 5. Sistemas modernos

| Recurso | Situação | Proposta |
|---|---|---|
| Ultrawide | funciona (testado em 3818×1492) | — |
| Latência | D3D12 com swapchain de espera; Vulkan sem | `VK_KHR_present_wait` |
| Antisserrilhado | MSAA 2x, 4x e 8x em D3D12 e Vulkan | — |
| Escala interna | 2x, 3x e 4x a janela em D3D12 e Vulkan | — |
| HDR e VRR | não verificados | VRR: testar em tela cheia. HDR: depois do lançamento |
| Vários núcleos | a CPU inteira fica em 6,5% | seção 7: é onde está o FPS |
| Portáteis (Steam Deck) | não testado | depois do Linux |

## 6. Pedidos seus ainda abertos

| Pedido | Como fazer | Pronto quando |
|---|---|---|
| Engasgo na troca de ilha (0,4 a 2,3 s) | carregar a ilha vizinha perto da ponte; dividir `LoadAllRequestedModels` entre quadros; limitar envio de textura por quadro | nenhum quadro acima de 50 ms na travessia |
| Texturas decodificadas pela GPU | compute shader para PVRTC e ETC, saída RGBA8 no início; compressão BC1/BC3 com cache em disco depois | imagem idêntica à da CPU e `texwait` zero |
| Gravação paralela dos lotes de mundo | só desenho: copiar os lotes na thread do jogo e gravar comandos em workers; física intocada | mesma imagem e menos tempo de emissão (hoje 1,3 a 2 ms) |
| Missões e timers "uma por uma" | percorrer o script com `tools/scm/` e jogar cada tipo com `LCS_SCRIPTS_30HZ=1` | lista completa; só então ligar por padrão |
| Arte do SteamGridDB | precisa da chave da API ou dos arquivos. As imagens de lá têm autores próprios: conferir a licença de cada uma antes de pôr no pacote | — |
| Save pelo CD, táxi, Kuruma duplicado, pedestres reagindo à mira livre | corrigidos ou medidos antes; falta você confirmar jogando | sua confirmação |
| Tabela exata do SpeedFX do SA | executável sem símbolos; baixo retorno | — |

## 7. Desempenho e Rust

### Rust: o que resolve e o que não

- **Não aumenta o FPS.** Na medição de 2026-12-02, cerca de 60% da thread principal era código do próprio jogo
  traduzido pelo Dynarmic e cerca de 30% era o desenho do port. Rust não toca nos 60%; nos 30%, o ganho vem de
  paralelizar, não da linguagem.
- **Não impede vazamento.** Rust seguro impede uso após liberação, estouro de buffer e corrida de dados. Aqui,
  quase tudo lida com ponteiros do jogo, o que exige `unsafe`.
- **Vazamento não é o problema medido:** memória estável em 6 voltas. O conhecido (`lglWorldCreator::add`) é da Rockstar.

### Onde vale a pena, depois do lançamento

Código que lê arquivos de terceiros e tem fronteira pequena, nesta ordem:

1. Decodificadores de textura (PVRTC, ETC, PNG de mods).
2. Catálogo de mods e leitor de WAD.
3. Extração de APK e IPA, hoje em Python: também tiraria o Python do pacote.

**Como migrar:** uma biblioteca estática com interface C (ponteiro, tamanho, código de erro), chamada pelo CMake;
crates copiadas para `third_party/` e build sem rede. Cada módulo entra ao lado do atual, roda os dois e compara byte
a byte, e só depois o C++ sai. **Critério de parada:** se o piloto (item 1) ficar mais lento ou complicar o build no
Linux, não segue.

Antes do Rust, UBSan no Linux e AddressSanitizer nos testes dos decodificadores acham a mesma classe de erro. O jogo
inteiro não roda com AddressSanitizer como está: ele ocupa a faixa de endereços onde carregamos o `libGame.so`.

### De onde vem o FPS

| Ordem | Mudança | Meta |
|---|---|---|
| 1 | Reescrever em C++ as funções quentes do jogo (`CRenderer::ScanWorld`, matrizes de osso, partes de `CWorld::Process`), uma a uma, comparando com o original | −2 ms por quadro |
| 2 | Gravação paralela dos lotes de mundo | −1 ms |
| 3 | PGO | a medir |
| 4 | Lógica e desenho em threads separadas. A thread original do jogo foi desligada de propósito (`PERFORMANCE.md` §4); reler o motivo antes | 1% low acima de 100 |

As metas são alvos, não previsões.

## 8. Plano

### Fase 1 — Alfa para Windows

| Dia | Tarefa | Pronto quando |
|---|---|---|
| 23/12 | Distribuição, mensagens, opções, licenças, guias do jogador, pacote | feito, com os testes da seção 9 |
| 24–27/12 | Instalar num Windows limpo (máquina virtual), do zip até jogar | outra pessoa instala só lendo o `LEIA-ME.txt` |
| 28/12 | Congelar o código; `python tools/release.py`; guardar `.map` e `.pdb` | zip e `.exe` com SHA-256 |
| 29–30/12 | Uma hora em cada API, em tela cheia, com missão, save, load e troca de ilha; outra máquina com NVIDIA ou Intel. Só correção de bloqueio | nenhuma falha sem causa conhecida |
| 31/12 | Publicar código, tag e release | — |

**Se atrasar, adie a data.** Itens que não se cortam: máquina limpa, conferência do `libGame.so`, saves e licença.
**Já cortados desta fase:** Linux, AppImage, limpeza de código, Vulkan como padrão.

### Fase 2 — Linux

1. Commit e cópia de segurança do notebook; juntar com este branch.
2. Corrigir a lista 4.3.
3. Rodar no notebook (Radeon integrada, driver RADV) com validação e comparar imagens.
4. UBSan em uma volta do benchmark.
5. AppImage testada em duas distribuições, com vídeo funcionando sem `ffmpeg` do sistema.

### Fase 3 — Engasgos, FPS e imagem

Troca de ilha → gravação paralela → funções nativas → texturas na GPU → PGO. Medir antes e
depois, em execuções intercaladas; reverter o que não atingir a meta.

### Fase 4 — Base

CI (Windows, Linux, testes e um teste que abre o jogo); dividir `main.cpp` e `d3d12_backend.cpp`;
auditoria das missões; piloto em Rust.

## 9. O que está fraco ou não foi verificado

**Não testado:** janela visível e tela cheia; NVIDIA, Intel e Windows 10; máquina
limpa; missões completas; save e load em Vulkan; perda real de GPU
(só simulada); controles e áudio.

**Não lido por inteiro:** `d3d12_backend.cpp`, `lcs_world_hd.cpp`, `global_menu.cpp`, `video_player.cpp`, a maior parte
do launcher e as ferramentas de extração. **A inspeção foi ampla, não linha a linha.**

**Sem conclusão:** causa dos fechamentos de 18/12; memória residente maior no Vulkan; segurança entre threads das
estruturas do Vulkan (nenhuma chamada fora da thread de desenho foi encontrada, mas nem todos os caminhos foram seguidos).

**Medições frágeis:** uma execução por configuração, num único PC. A divisão 60/30 da CPU é de 2026-12-02.

## 10. Opções que faltavam implementar (23/12, noite)

As opções herdadas do launcher do Vice City Stories que não faziam nada agora funcionam, no jogo e no launcher, nas oito
línguas. Os padrões mantêm o comportamento de antes. As chaves estão em [CONFIGURACAO.md](CONFIGURACAO.md).

| Commit | O que entrou |
|---|---|
| `4299977` | Layout do controle, mira livre, zonas mortas, velocidade da câmera e opções da câmera do mouse |
| `7c5194d` | Exposição, ritmo original de 30 FPS, barras nas cutscenes, comportamento em segundo plano, saída de som |
| `94a1daa` | Texturas `.png` e `.dds` nos mods; liga/desliga e prioridade do launcher, que o jogo nunca tinha lido |
| `33df1d6` | Central de polícia (também no DualSense) e alto-falante do controle |
| `6e67027`, `23d6d3e` | Cadência de tiro no carro; ícones clássicos de botões |
| `b81882e` | Todas as frases do menu nas sete traduções |
| `c79905a` | `world.fps_target`: distâncias e população cedem abaixo da meta |
| `c562995` | `world.distant_traffic`: carros nas vias ao longe, com faróis à noite |
| `e6135ab` | `world.distant_crowds` e `world.crowd_bands`: pedestres ao longe, trocados por reais ao chegar perto |

**Como os carros e pedestres distantes funcionam** (`src/game/lcs_distant.cpp`): seguem a malha de caminhos do próprio jogo;
no fim de `CRenderer::RenderVehicles`, um carro ou pedestre real é desenhado outra vez em cada lugar. O jogo só move os
ossos de quem está na tela, então o passo de cada modelo é gravado de um pedestre real (`walk_cycle.h`) e repetido.

**Limites:** só usam modelos que estão nas ruas naquele momento, com até 15 cópias de cada; não têm sombra, colisão nem
semáforo; o pedestre que vira real sai parado: em 180 quadros andou
2,5 m, contra 3,2 a 3,3 m de um pedestre comum. A troca não reduz quantos pedestres o jogo simula: ele repõe os que saem. Com o alcance de visão baixo, a
faixa encolhe.

**Verificado:** Windows em D3D12 e Vulkan, com as camadas de validação, e Linux em Vulkan (RADV); custo na thread do jogo de
0,2 a 0,8 ms por quadro. **Não verificado:** controle físico (alto-falante, vibração), missões jogadas do começo ao fim,
sessões longas, compreensão das falas da central ao ouvido.

### Teste da vida distante em missões e em combate (23/12, noite)

**Defeitos encontrados na versão `047461c` e corrigidos:**

- Com a câmera do roteiro longe do jogador, pessoas reais surgiam a 13–21 m dele e outras eram retiradas a 38–51 m; havia cópias a 9 m.
  Agora a distância vale a partir do jogador e da câmera, e não há troca com a câmera a mais de 40 m do jogador.
- Missões que pedem ruas vazias (densidade 0) continuavam com carros e pessoas ao longe. A densidade do roteiro agora é seguida.
- Carros de missão serviam de modelo e apareciam até 15 vezes. Carros e personagens de missão não são mais copiados.
- Depois de um teleporte ou de carregar um jogo, ficavam cópias do lugar anterior a 58 m do jogador. Agora são esquecidas.
- A matriz dos nós do carro copiado ficava alterada depois do desenho. Agora é restaurada.

**Como foi testado:** `LCS_DIAG_DISTANT_TEST` com `LCS_DIAG_DISTANT_CHECK=1` (ver `DIAGNOSTICO.md`): andar entre as cópias, socos, tiros,
explosões, atropelamento, mira de precisão, alta velocidade, densidade 0, câmera do roteiro, interior, teleporte, morte, prisão e carregar jogo,
mais as missões 9 a 117 lançadas uma a uma. Resultado: nenhuma violação e nenhum travamento nas 109 missões.

Dezessete missões (10 a 22, 52, 64, 111 e 115) já tinham terminado no fim do tempo de teste e foram menos exercitadas.

**Travamentos das missões 23, 42, 84, 91 e 100: eram do teste, não do jogo.** Antes de lançar uma missão, o roteiro principal marca "em
missão" e espera (sub-rotina 31982; as missões 24 a 33 fazem o mesmo no próprio lançador, e a 81 espera dentro dela), para que os roteiros
de rua encerrem primeiro. A bancada pulava essa espera: o roteiro `ANG` encerrava depois e devolvia modelos que a missão tinha acabado de
carregar; na troca de ilha o jogo os descarregava, e criar o carro ou a pessoa travava. A 23 (corrida) foi lançada a pé, e o jogo só a lança
com o jogador numa moto do modelo 210. Com o lançamento igual ao do jogo, as cinco funcionam; com `LCS_DIAG_MISSION_ROUGH=1`, que repete o
lançamento antigo, a 91 e a sequência 40, 41, 42 voltam a travar.

**Vulkan:** a camada de validação acusou um `VkPipeline` não destruído ao fechar o jogo. Não corrigido.

**Limite do método:** lançar uma missão e ir aos seus marcadores não é jogá-la até o fim.
