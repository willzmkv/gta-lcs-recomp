# glslang (vendorizado)

- Origem: <https://github.com/KhronosGroup/glslang>, tag `vulkan-sdk-1.4.370.0`
  (`d1af4663be4afac702c852479b233a93272165b9`), versão **16.7.0**.
- Licença: BSD-3-Clause e outras permissivas (`LICENSE.txt`).
- Incluído: `glslang/` e `SPIRV/`. Removidos: testes, executável, interface C, `ExtensionHeaders/`
  e scripts de build do upstream. `glslang/build_info.h` foi gerado a partir de `build_info.h.tmpl`.
- `CMakeLists.txt` é nosso: compila tudo numa única biblioteca estática (`lcs_glslang`), sem
  SPIRV-Tools.

Uso: o jogo traz shaders GLSL ES traduzidos em tempo de execução para HLSL
(`src/graphics/shader_compiler.cpp`); o D3D12 compila esse HLSL com `d3dcompiler` e o Vulkan com o
front end HLSL do glslang. **O upstream marcou o front end HLSL como depreciado** e vai removê-lo na
próxima versão maior: não atualizar para a 17 sem antes trocar o compilador (DXC ou Slang).
