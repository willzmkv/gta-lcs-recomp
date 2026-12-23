# Auditoria de lançamento — 2026-12-23

Estado do port no Windows e no Linux, o que falta para a primeira versão pública e o plano.
Base: branch local `feature/vulkan`, sem push. Segunda versão, revista depois de uma crítica independente.
Entra como fato só o que foi medido ou lido no código; o resto está marcado como **não verificado**.

**A inspeção foi ampla, mas não linha a linha.** Os arquivos que não foram lidos por inteiro estão na seção 9.

## 1. Veredito

O jogo em si está pronto para um **alfa público no Windows**. O produto em volta dele, não. O que impede o
lançamento hoje:

1. **Não está decidido como o jogo chega ao jogador.** O launcher foi feito para compilar o port no PC de cada um,
   mas a peça que instala o compilador não existe. Num PC sem Visual Studio ninguém passa da primeira tela.
2. O `lcs.exe` precisa de DLLs do Visual C++ que um Windows limpo pode não ter.
3. Vários botões do launcher e dez opções do jogo não fazem nada.
4. Há arte da Rockstar no repositório, que é público.
5. Cinco fechamentos inesperados em 18/12 continuam sem causa.

**Recomendação:** publicar um `lcs.exe` já compilado, tirar a compilação do caminho do jogador e lançar só para
Windows, como alfa. O Linux sai depois.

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

### 4.1 Bloqueiam o lançamento

1. **Distribuição.** `tools/setup_vs.py` não existe (`launcher/model/tasks.cpp:756`). No Linux, o launcher chama
   `build.py --install-deps`, opção que o `build.py` não tem. Sem compilador, `doctor.py` responde "tools" e o
   launcher não libera o botão Jogar (`screens.cpp:407`), mesmo com um `lcs.exe` pronto na pasta.
2. **DLLs.** `lcs.exe` importa `MSVCP140`, `VCRUNTIME140` e `VCRUNTIME140_1`. Também importa `MFPlat` e
   `MFReadWrite`, ausentes nas edições N do Windows. O launcher já usa a versão estática.
3. **Python.** O launcher depende dele para verificar e extrair; o pacote precisa levar um.
4. **Ferramentas inexistentes** chamadas por botões: `backup.py`, `report.py`, `update.py`, `build_dir.py`,
   `rip_disc.py`. "Atualização automática" diz que baixa mudanças e só recompila. A escolha da pasta de build grava
   `.lcs-build-dir`, mas o launcher lê `.vcs-build-dir`.
5. **Pasta do projeto VCS.** Sem `tools/build.py` por perto, o launcher procura `%LOCALAPPDATA%\VCSRecomp\engine`
   (`tasks.cpp:216`). Quem tiver o launcher do Vice City pode ver um abrir a pasta do outro.
6. **`libGame.so` não é conferido.** Os ganchos usam endereços da versão 2.4.379; outra versão seria corrompida
   em silêncio.
7. **Falhas ao abrir são mudas.** Se `libGame.so` não mapear (`main.cpp:1532`) ou nenhum renderizador iniciar, o jogo
   some sem mensagem.
8. **Pasta sem permissão de escrita.** Configuração, saves, caches e logs são relativos à pasta do jogo. Em
   `Arquivos de Programas`, falham.
9. **Dez opções sem efeito:** `display.aspect`, `display.hud`, `display.scale`, `display.msaa`,
   `display.skip_intro`, `audio.volume`, `audio.music_volume`, `enhance.free_cam_speed`, `mods.enabled`,
   `graphics.texture_replacements`.
10. **Arte da Rockstar no repositório público:** `launcher/assets/toni.png`, `hero.png`, `grid.png`, `logo.png`,
    `icone.png` e o ícone. Apagar do branch não apaga do histórico.
11. **Licença.** O repositório é GPLv3: publicar o executável exige publicar o código exato que o gerou, e ele está
    só no seu PC. Faltam os avisos das bibliotecas. `fonts/Pricedown` tem licença não verificada: fora do pacote.
12. **Fechamentos de 18/12** (`abort` em `ucrtbase.dll`). Causa desconhecida. O relatório novo mostra a pilha do
    próximo, desde que o `.map` e o `.pdb` da versão sejam guardados.
13. **Detector de "mundo sumindo" sempre ligado** (`main.cpp:2825`): capturas de até 33 MB na pasta do jogo. Aqui há 23.

### 4.2 Robustez

- **Saves:** `rename` no Windows falha quando o destino existe, e no Android substitui (`callbacks.cpp:1310`).
  `fopen` não força modo binário. Não se sabe se o save usa esses caminhos; testar sobrescrever um slot.
- D3D12 ignora o resultado de `Present` (`d3d12_backend.cpp:5502`) e `Signal` (`:5547`). Efeito de um reset do driver:
  não testado.
- `ElfImage::load` não valida deslocamentos nem relocações. Conferir o hash (item 6) resolve na prática.
- `format_arm64_vsnprintf` (`callbacks.cpp:129`) só repassa inteiros: `%f` do jogo sai errado.
- A barra de carregamento nunca é desenhada, nos dois renderizadores: a tela fica preta.
- A parada 5 do benchmark derruba e mata o jogador; o número dela não vale.

### 4.3 Só no Linux

- O jogo só abre se iniciado na pasta certa (`resolve_project_root` não tem ramo Linux).
- Vídeos dependem de `ffmpeg` instalado (`video_player.cpp:527`).
- `mmap` com `MAP_FIXED` em `callbacks.cpp:185`, `dynarmic_core.cpp:210` e na carga do ELF pode sobrescrever memória
  em uso; `win32_compat.cpp:61` já faz da forma segura.
- O teste para pular vídeo lê o botão do mouse num evento de teclado (`window.cpp:981`).
- Estouro de pilha fora da thread principal não gera relatório.
- O trabalho do notebook segue **sem commit** (47 entradas no `git status`): se o disco falhar, some.

### 4.4 Manutenção

- `main.cpp` tem 5811 linhas, a maior parte em uma função; `d3d12_backend.cpp`, 5802.
- 133 variáveis `LCS_*` em 179 leituras. 10 alvos de teste, nenhum abre o jogo. Não há CI.
- `HANDOFF.md` é de 2026-11-25.

## 5. Sistemas modernos

| Recurso | Situação | Proposta |
|---|---|---|
| Ultrawide | funciona (testado em 3818×1492) | — |
| Latência | D3D12 com swapchain de espera; Vulkan sem | `VK_KHR_present_wait` |
| Antisserrilhado | a opção MSAA não faz nada | começar por SMAA ou FXAA, que não mexem nos passes PS2; MSAA depois |
| Escala interna | a opção não faz nada | a GPU sobra: ligar supersampling de 1,5× e 2× dá ganho visível a custo baixo |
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
| Arte do SteamGridDB | precisa da chave da API ou dos arquivos. **Atenção:** essa arte também é da Rockstar; melhor o jogador baixar do que ela ir no pacote | — |
| Launcher com as mesmas opções do jogo | depois de resolver as opções sem efeito | listas iguais |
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
| 24/12 | Decidir a distribuição. Primeiro zip: CRT estático, Media Foundation opcional, Python incluído, launcher que aceita `lcs.exe` pronto e pasta própria (não a do VCS) | abre numa máquina virtual limpa sem Visual Studio |
| 25–26/12 | Conferir `libGame.so` (recusar) e WADs (só avisar, por causa de traduções e mods); mensagens ao falhar na abertura; teste de escrita na pasta; esconder botões quebrados; aviso de GPU perdida no D3D12; `rename` e modo binário | cada caso provocado mostra um texto claro; sobrescrever um save funciona |
| 27/12 | Opções sem efeito: ligar volume, música e pular abertura; esconder as demais. Detector desligado por padrão. Arte própria no launcher. Avisos de licença | toda opção visível muda algo; sessão normal não grava capturas; nenhuma arte do jogo no pacote |
| 28/12 | Congelar o código. Zip candidato, `.map` e `.pdb` guardados. README do jogador, problemas conhecidos (aviso do SmartScreen, engasgo inicial dos shaders), `HANDOFF.md` | outra pessoa instala só lendo o README |
| 29–30/12 | Uma hora sua em cada API, em tela cheia, com missão, save, load e troca de ilha. Outra pessoa numa máquina com NVIDIA ou Intel. Só correção de bloqueio | nenhuma falha sem causa conhecida |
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

Troca de ilha → escala interna e SMAA → gravação paralela → funções nativas → texturas na GPU → PGO. Medir antes e
depois, em execuções intercaladas; reverter o que não atingir a meta.

### Fase 4 — Base

CI (Windows, Linux, testes e um teste que abre o jogo); dividir `main.cpp` e `d3d12_backend.cpp`; `%f` no
`vsnprintf`; auditoria das missões; piloto em Rust.

## 9. O que está fraco ou não foi verificado

**Não testado:** janela visível e tela cheia; NVIDIA, Intel e Windows 10; Linux em GPU real com este código; máquina
limpa; launcher rodando com a opção nova (só compilado); missões completas, save e load em Vulkan; perda real de GPU
(só simulada); controles e áudio.

**Não lido por inteiro:** `d3d12_backend.cpp`, `lcs_world_hd.cpp`, `global_menu.cpp`, `video_player.cpp`, a maior parte
do launcher e as ferramentas de extração. **A inspeção foi ampla, não linha a linha.**

**Sem conclusão:** causa dos fechamentos de 18/12; memória residente maior no Vulkan; segurança entre threads das
estruturas do Vulkan (nenhuma chamada fora da thread de desenho foi encontrada, mas nem todos os caminhos foram seguidos).

**Medições frágeis:** uma execução por configuração, num único PC. A divisão 60/30 da CPU é de 2026-12-02.
