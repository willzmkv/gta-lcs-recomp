# Vulkan: cabeçalhos, volk e VMA (vendorizados)

| Pasta | Origem | Versão | Licença |
| --- | --- | --- | --- |
| `vulkan-headers/` | <https://github.com/KhronosGroup/Vulkan-Headers> | `vulkan-sdk-1.4.370.0` (`ca4ece4`) | Apache-2.0 / MIT |
| `volk/` | <https://github.com/zeux/volk> | `vulkan-sdk-1.4.370.0` (`14a0f43`) | MIT |
| `vma/` | <https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator> | `v3.5.0` (`0f1a757`) | MIT |

- Dos cabeçalhos ficaram só os em C (`*.h`); os `*.hpp`/`*.cppm` não são usados.
- **volk** carrega `vulkan-1.dll` / `libvulkan.so.1` em tempo de execução: o executável abre em
  máquinas sem Vulkan e o SDK não é necessário para compilar nem para jogar.
- **VMA** subaloca memória de GPU (a especificação só garante 4096 alocações simultâneas e o mundo HD
  passa de 20 mil recursos).
