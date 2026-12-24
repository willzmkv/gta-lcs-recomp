# Opus (vendorizado)

- Origem: release oficial <https://downloads.xiph.org/releases/opus/opus-1.5.2.tar.gz>, SHA-256
  `65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1` (conferido com o `SHA256SUMS.txt` do
  mesmo site), licença BSD de 3 cláusulas (`COPYING`).
- Removidos por não serem usados no build: `dnn/`, `doc/`, `m4/`, `meson/`, `tests/`, `celt/tests/`,
  `silk/tests/`, `celt/dump_modes/`, os programas de demonstração de `src/` e o restante do build do
  autotools (`configure.ac` e `Makefile.am` ficaram: o CMake do Opus lê os dois).
- Sem modificações no código-fonte.

Integração: `CMakeLists.txt` raiz faz `add_subdirectory(third_party/opus)` como biblioteca estática (`opus`);
usado só por `src/audio/dualsense_bluetooth.cpp`, para o som do DualSense por Bluetooth.
