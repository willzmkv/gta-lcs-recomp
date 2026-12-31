GTA: LIBERTY CITY STORIES NO PC: COMO INSTALAR

Este é um port feito por fãs. Ele não traz nada do jogo: você entrega as suas cópias das versões de
Android e de iPad, e o launcher monta o jogo no seu computador.


O QUE VOCÊ PRECISA

- Windows 10 ou 11 de 64 bits.
- Processador de 64 bits com SSE4.
- Placa de vídeo com Direct3D 12 ou Vulkan 1.3, com o driver em dia.
- 8 GB de memória.
- Cerca de 6 GB livres no disco do jogo e mais 8 GB no disco do Windows se o compilador da Microsoft
  ainda não estiver instalado.
- Internet na primeira vez, para baixar o compilador e a biblioteca do FSR.
- O arquivo Android do jogo, versão 2.4.379, de 64 bits (arm64-v8a): .apk, .apks, .apkm ou .xapk.
- O arquivo .ipa do jogo para iOS, versão 1.14 (build 1.21, iOS mínimo 8.0), completo e sem modificações: cerca de 2 GB.
  É o mesmo app para iPhone e iPad.

O Python já vem junto. O compilador C++ não: ele é gratuito, mas quem o distribui é a Microsoft. O
launcher baixa o instalador oficial e o abre com as opções certas; o Windows pede sua autorização.


PASSO A PASSO

1. Extraia o .zip inteiro numa pasta sua, como Documentos ou Jogos. Não use "Arquivos de Programas" nem
   abra o launcher de dentro do .zip. (Quem baixou o .exe único só precisa abri-lo: ele se extrai ao lado.)
2. Abra o LCSLauncher.exe.
3. SUAS CÓPIAS DO JOGO: solte o arquivo Android e o .ipa na janela, ou clique em "Escolher".
4. FERRAMENTAS DE COMPILAÇÃO: se o compilador faltar, clique em "Instalar ferramentas de compilação".
5. COMPILAR O JOGO: clique em "Compilar o jogo". Só a primeira vez demora; depois só o que muda é refeito.
6. Jogue.


NO LINUX

Baixe o .AppImage, permita que ele seja executado (propriedades do arquivo, ou chmod +x) e abra-o. Precisa de um
sistema de 2024 ou mais novo (glibc 2.39), Python 3 e placa de vídeo com Vulkan 1.3; os passos 3 a 6 são os mesmos. O
compilador vem dos pacotes da sua distribuição: o launcher os instala com a sua senha. O jogo é montado em
~/.local/share/LCSRecomp/install. Para ver os vídeos do jogo, tenha o ffmpeg instalado.


SE O WINDOWS MOSTRAR "O WINDOWS PROTEGEU O COMPUTADOR"

O launcher não tem assinatura digital paga, então o SmartScreen avisa. Confira se o arquivo veio da página
oficial (o código SHA-256 está ao lado do download) e então use "Mais informações" e "Executar assim mesmo".
Não desligue o antivírus.


NO JOGO

- Esc abre o menu, com vídeo, gráficos, controles e som.
- Mods: crie uma pasta para cada um dentro de "modloader" (veja modloader/README.md).
- Seus saves ficam em gtalcs/userdata. O launcher guarda cópias deles quando você pede ("Fazer backup").
- Para trocar o jogo de lugar, mova a pasta inteira.


O QUE JÁ SABEMOS

- Guarde cópias dos seus saves: a história ainda não foi jogada do começo ao fim nesta versão.
- A versão de Windows foi testada no Linux, pelo Proton, e ainda não num PC com Windows.
- O FSR 3.1 e o 4.1 (menu Gráficos) usam uma biblioteca da AMD que a montagem do jogo baixa. Sem internet nessa hora, o
  resto funciona e a opção aparece como indisponível. O FSR 4.1 só existe em algumas placas da AMD.
- Outras versões do jogo não funcionam: o port foi feito para a 2.4.379 de Android e a 1.14 de iOS.
- Na primeira partida o jogo pode engasgar um pouco enquanto prepara os efeitos da sua placa de vídeo.


SE ALGO DER ERRADO

O launcher tem um relatório de problema: ele junta os registros e o estado do computador num arquivo, sem os
arquivos do jogo e sem os seus saves. Leia-o antes de mandar e anexe-o em
https://github.com/willzmkv/gta-lcs-recomp/issues


CRÉDITOS

- Textos do jogo em português: "Tradução Definitiva GTA LCS Android", da comunidade.
- Ícones de botões: Kenney (www.kenney.nl), CC0.
- Bibliotecas usadas: THIRD_PARTY_LICENSES.txt.


Este projeto não tem ligação com a Rockstar Games nem com a Take-Two. Compre o jogo.
