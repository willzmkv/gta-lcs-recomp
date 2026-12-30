# Dano e física dos carros: estudo (30/12/2026)

Estudo do mod Proper Vehicle Damage (III/VC/SA, x86) e do código de dano do LCS, para fazer a nossa própria versão
depois da 1.0.0. **Em teste em `exp/car-dents`** (ver "Ordem sugerida"). O mod serve só para entender a ideia: nenhum código, tabela ou arquivo
dele entra no repositório ou no pacote. Não achei o código-fonte publicado (busca no GitHub em 30/12).

De onde vem cada afirmação: "lido" é o que está no código descompilado (Ghidra) ou no `.ini` do mod; "a confirmar" é
dedução minha, que precisa de teste no jogo.

## Como o mod funciona (lido)

- Usa a biblioteca de física Jolt. No modo padrão (`Mode=0`, "Body damage only") o jogo continua dirigindo o carro e só a
  lataria amassa. A física completa (`Mode=1`) é marcada como experimental pelo próprio autor.
- O carro vira uma gaiola de nós ligados por barras, com anéis a cada 0,33 m (jogador) ou 0,42 m (outros).
- A cada batida, pega o ponto de contato que o jogo já calculou e empurra os nós na direção do impacto:
  - a profundidade cresce com a velocidade da batida (0,035 m por m/s no `.ini`, no máximo 0,75 m por batida) e é
    dividida por uma resistência própria de cada modelo, diferente para frente, traseira, laterais e teto;
  - a largura depende do que bateu: pessoa e moto marcam estreito, outro carro marca médio, objeto segue o próprio
    tamanho, e parede ou prédio marca largo;
  - a força cai suavemente do centro para fora, com pequena variação por nó, para o amassado não parecer um carimbo;
  - metal já amassado resiste mais (endurecimento logarítmico) e há um limite total de 0,9 m;
  - a cabine é mais dura que a frente e a traseira, e o teto tem fator próprio.
- A malha do carro é refeita com mais vértices (arestas de até 0,22 m), senão não há o que dobrar. Isso é feito em
  fatias, ao longo de vários quadros, e a malha segue os nós.
- Rodas próximas do impacto entortam ou soltam, portas e para-choques cedem e caem, vidros quebram, e a colisão do carro
  acompanha a lataria. No máximo 4 carros são simulados ao mesmo tempo, num raio de 60 m. (Este item vem do `.ini` e dos
  textos do mod; essas funções não foram estudadas, nem a física completa do `Mode=1`.)

## Como o LCS faz hoje (lido, `libGame.so`)

| O quê | Onde (RVA) |
| --- | --- |
| `CAutomobile::VehicleDamage(impulso, peça)` | `0x4c67c8` |
| `CDamageManager::ApplyDamage` | `0x4ead0c` |
| `CPhysical::ProcessCollisionSectorList` | `0x34a278` |
| `CPhysical::ApplyCollision` (dois corpos) | `0x34e4e8` |
| `CPhysical::ApplyCollisionAlt` | `0x350148` |
| `CAutomobile::Fix` | `0x4d70e4` |
| `Lucid::C_Mesh::Render` e `C_Batch::Render` | `0x55d634` e `0x55b5fc` |

- O dano é por peça inteira: a colisão diz a peça atingida (1 a 17) e, acima de um limite, ela passa ao próximo estado
  (inteira, amassada, solta). Por isso toda batida no mesmo para-lama fica igual.
- O veículo guarda da batida mais forte o impulso (`+0x164`), o outro objeto (`+0x168`), a direção (`+0x170`) e a peça
  (`+0x180`). **O ponto de contato não é guardado.** Ele existe no `CColPoint` passado a `ApplyCollision` e
  `ApplyCollisionAlt`, chamadas pela PLT: dá para lê-lo ali, sem mexer no resultado.
- Abaixo de impulso 25 nada acontece (há dois modelos com limite 1). A velocidade do jogo é em metros por 1/50 s. Para um
  carro de 1500 kg: 25 / 1500 = 0,0167; × 50 = 0,83 m/s, se o impulso for massa × variação de velocidade (a confirmar).
- As funções de desenho recebem um modelo por peça, e carros do mesmo modelo usam a mesma malha (a confirmar para todas as
  peças). Mudar os vértices direto amassaria todos os carros iguais da rua.

## Proposta para o nosso

Não precisamos da Jolt nem da gaiola para o resultado que aparece na tela. A ideia:

1. **Lista de amassados por carro.** Um hook nas funções de colisão guarda, no espaço do carro: ponto, direção,
   profundidade e raio. Até 16 por carro; batidas próximas se juntam, com resistência crescente e limite.
2. **O renderer dobra a lataria.** Só o carro amassado ganha uma cópia da malha: triângulos cortados perto da batida,
   vértices deslocados pela soma dos amassados e normais refeitas, para a luz mostrar o vinco. Os outros carros do modelo
   continuam na malha compartilhada. A cópia só é refeita quando o carro bate de novo. A primeira ideia, dobrar no
   shader, pedia mudar os shaders dos modelos no Vulkan e no D3D12 e uma malha densa para todos.
3. **Qual carro é este desenho?** O desenho passa por uma fila (`BatchedModel::C_DeferredBatchManager`). O número do carro
   viaja no lote, no espaço do último osso, que os carros não usam, e chega no terceiro valor de
   `vc_ins_vec4_texture_params` (constante 25). `CEntity::Render` só desenha na hora as peças sem vidro; a carroceria e
   as portas saem logo depois, em `RenderAlphaElements`.
4. **Coordenadas.** Os amassados ficam no espaço do carro. O jogo desenha em mundo + `gCurrentViewOffs`; cada peça volta
   ao espaço do carro pela matriz dela.
5. O dano original continua (peças soltas, fumaça, explosão, missões). O amassado some em `Fix`, na oficina e quando o
   veículo é apagado, porque a vaga do pool é reaproveitada.

### Ordem sugerida

1. Protótipo (30/12/2026): `enhance.car_dents=1`, no menu como "Lataria amassada", ligado por padrão (decisão do usuário, 30/12/2026). `LCS_DIAG_DENT=1`
   põe três amassados no primeiro carro; `=2` só registra as batidas. Visto no jogo:
   - Batida contra parede, grade e outro carro, no Vulkan; amassado fixo também no D3D12 (Proton).
   - Outro carro do mesmo modelo continua intacto. O passe de sombra desenha a malha amassada.
   - Explosões (`CExplosion::AddExplosion`, menos o molotov) afundam os carros em volta, até 7 m; o que explode estufa.
   - `CAutomobile::Fix` alisa. Todo carro criado (`CVehicle::CVehicle`) começa liso, inclusive ao carregar um save.
   - Cada peça refeita custa de 0,07 a 0,5 ms na CPU, só quando o carro bate; o limite é cerca de 2 ms por quadro, e o que
     sobra fica para o quadro seguinte.
   Falta ver os vetores de movimento com FSR, a troca de save jogando e uma sessão longa no trânsito.
   Largura da batida (30/12/2026): antes, cada contato fazia uma cova redonda; um caminhão reto na parede toca em dois
   pontos perto do centro e ficava em V. Agora o amassado guarda a faixa onde as caixas de colisão dos dois se cruzam:
   parede achata a frente toda, poste marca V, meia frente amassa só de um lado. O metal cede até `0,15 + 1,5 × profundidade`
   atrás do plano, na frente do eixo, com vincos, e o capô empena. Veículo pesado amassa menos. `LCS_DIAG_DENT=3` a `8`
   põem parede, poste, meia parede, lateral, tiros e golpes, e parede acima de 90 km/h no primeiro veículo, sem bater. `=9` leva o
   carro do jogador a 126 km/h; `=10` (com `LCS_DIAG_CROUCH=6:s LCS_DIAG_TYRES=1`) prende um Kuruma na frente dele para apanhar.
2. Ajustar profundidade e largura jogando.
3. Feito em 30/12/2026, em `lcs_car_dents.cpp`:
   - **Peças.** Dentro de `CAutomobile::VehicleDamage`, uma vez por amassado novo (`loosen`): capô, mala e portas balançam e
     depois caem; para-choques e para-lamas caem. Usa `SetDoorDamage`, `SetPanelDamage` e `SetBumperDamage` do jogo.
   - **Rodas.** Só uma única batida que tire 25 m/s (90 km/h) do carro e alcance a roda (`kWheelSpeed`, `wheel_hit`): o pneu
     estoura (`BurstTyre`) e a roda fica torta depois de cada `PreRender`. Batidas mais lentas não contam nem aprofundam a rápida (`Dent::hard`).
   - **Colisão.** O `CColModel` é um por modelo. As chamadas de `CCollision` recebem uma cópia do carro amassado, com esferas e
     vértices movidos na horizontal. Os planos dos triângulos são da cópia e saem pela função do jogo antes de ela mudar.
   - **Tiros e golpes.** Marcas pequenas, até 16 por carro, separadas dos amassados. O ponto vem de `CVehicle::InflictDamage`;
     o dos chumbos da escopeta, de `lcs_tyres.cpp`; o dos golpes, de `gaTempSphereColPoints`.
   - **Frestas.** Borda aberta que se moveu ganha uma tira de 2 cm por trás. Vidro não.
4. Falta: vidros trincarem pelo amassado, a peça que cai sair já amassada, e física de direção além do pneu estourado.

### Riscos

- Vulkan, D3D12 e a passagem de sombra precisam da mesma deformação, senão a sombra não bate com o carro.
- FSR e geração de quadros: os vetores de movimento precisam usar a mesma posição deformada.
- Ocupantes e interior podem atravessar o teto ou a porta: a cabine precisa de um limite menor.
- O amassado não vai para o save: um carro guardado na garagem volta liso, a menos que isso seja feito à parte.
- Motos, barcos e helicópteros têm outro caminho de dano e ficam para depois.
