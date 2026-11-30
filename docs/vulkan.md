# Vulkan (fase 8a)

`vulkan-1.dll` é próprio: uma DLL PE com os comandos gerados do registro da Khronos, que chegam ao `libvulkan.so.1` do Linux pelo mesmo thunk PE→host do OpenGL (`NtWbUnixCall`). É a base do DXVK (8b): D3D11 vira Vulkan dentro do processo Windows e o Vulkan sai daqui.

## Arquivos

| Onde | O que é |
|---|---|
| `tools/vk_spec.py` | lê o `vk.xml` (o dos Vulkan-Headers do submódulo do DXVK, 1.4.363) e escreve `spec/vk.spec` |
| `spec/vk.spec` | fonte única: 730 comandos e as extensões (`ok` ou `hide` com o motivo) |
| `tools/gen_vk.py` | gera do spec os thunks PE, o `.def`, a tabela do driver e os ids |
| `dlls/vulkan-1/` | `vkGetInstanceProcAddr`/`vkGetDeviceProcAddr` e o `vkthunk.h` |
| `src/gui/vulkan.c` | driver (`winbridge-gui.so`): carrega o `libvulkan.so.1`, chama os comandos, faz à mão os que precisam parecer Windows |
| `src/wbcore/win_vk.c` | host: superfícies de HWND, capabilities, swapchains, present |
| `include/wb/vkinfo.h` | o protocolo entre PE, host e driver |

Regerar o spec quando o `vk.xml` mudar:

```sh
python3 tools/vk_spec.py third_party/dxvk/include/vulkan/registry/vk.xml > spec/vk.spec
```

O `vk.xml` do Ubuntu 24.04 (1.3.275) é velho demais: não conhece `VK_KHR_load_store_op_none`, que o DXVK 3.2 exige, e uma extensão fora do spec não aparece para o programa. A partir do 1.4.3xx o registro divide cada versão em partes internas (`VK_BASE_VERSION_1_0`, `VK_COMPUTE_…`, `VK_GRAPHICS_…`); o `vk_spec.py` as trata como `VK_VERSION_1_0`, senão os comandos do núcleo deixam de ser exportados.

## Caminho de uma chamada

Cada comando é um thunk que põe os argumentos em slots de 64 bits e o resultado no slot depois do último (o esquema do `gl_thunks.c`). Há três bibliotecas no `NtWbUnixCall`:

- `WB_UNIX_VK`: direto ao driver. O driver resolve a função uma vez com `vkGetInstanceProcAddr` da última instância (os trampolins do loader despacham pelo handle) e chama pelo wrapper da assinatura (`vk_host.c`, gerado).
- `WB_UNIX_VKWSI`: os comandos de janela vão ao host, que conhece os HWND: `vkCreateWin32SurfaceKHR`, `vkGetPhysicalDeviceWin32PresentationSupportKHR`, `vkDestroySurfaceKHR`, as capabilities (1 e 2), criar/destruir swapchain e `vkQueuePresentKHR`. O host usa as outras duas.
- `WB_UNIX_VKDRV`: só host→driver, para fazer e posicionar a superfície nativa.

Os comandos que retornam `VkResult` começam com `VK_ERROR_INITIALIZATION_FAILED` no slot: sem driver ou sem `libvulkan`, o programa vê uma falha, não um sucesso falso.

## O que o programa vê

O objetivo é parecer um driver Windows:

- **Extensões.** Só as marcadas `ok` no spec. Ficam escondidas:
  - as de outras plataformas (`wayland_surface`, `xlib_surface`, `headless_surface`…);
  - as provisórias;
  - as de handles Win32 (não há como exportar memória para um `HANDLE`);
  - `KHR_display` e parentes;
  - as de fd e DRM;
  - todas cujas structs carregam ponteiros de função, como `debug_utils` e `debug_report`: o driver chamaria código com ABI Windows.
- **`VK_KHR_win32_surface`** aparece e vira `VK_KHR_wayland_surface` com display ou `VK_EXT_headless_surface` sem display (`WB_NO_DISPLAY=1`, ou `WB_VK_HEADLESS=1` para forçar).
- **Camadas:** nenhuma. Não há lista de ICDs: há um driver, o do host.
- **Versão:** limitada a 1.3, que é o que os thunks conhecem (instância e `apiVersion` do dispositivo).
- **`VkAllocationCallbacks`:** nunca chegam ao host (seriam funções com ABI Windows). Vão como `NULL`, e o driver usa o alocador dele.
- **`vkGetInstanceProcAddr(NULL, …)`** só dá os comandos globais. Com uma instância, dá o que o driver tem. `vkGetDeviceProcAddr` só dá comandos de dispositivo, e `NULL` para os de instância (o comportamento do loader 1.3 do Windows).

## Janelas

- **Superfície.** `vkCreateWin32SurfaceKHR` funciona antes do `ShowWindow`, como os programas D3D fazem. Com display, o driver cria um `wl_subsurface` do top-level, como as janelas GL da 7c-6, e uma `VkSurfaceKHR` Wayland em cima dele. Enquanto a janela não está na tela, o subsurface fica solto, e entra no primeiro present.
- **Capabilities.** `currentExtent`, `minImageExtent` e `maxImageExtent` valem a área cliente da janela, como no Windows. No Wayland o tamanho fica a cargo do programa (`0xFFFFFFFF`).
- **Present:**
  - o subsurface acompanha a janela (posição, recorte e escala pelo `wp_viewporter`);
  - depois do present, o top-level recebe commit se o tamanho dele já bate com o quadro;
  - uma swapchain com tamanho diferente do da janela recebe `VK_SUBOPTIMAL_KHR`, e o programa a recria (no Windows vem `VK_SUBOPTIMAL_KHR` ou `VK_ERROR_OUT_OF_DATE_KHR`, conforme o driver).
- **Movimento e destruição.** `SetWindowPos` reposiciona os subsurfaces (`vk_windows_moved`). `DestroyWindow` tira as superfícies da tela, e o programa ainda as destrói.
- **Vsync.** Com `WB_VK_VSYNC=1`, FIFO é FIFO. Sem ele, o driver troca FIFO por MAILBOX ou IMMEDIATE, porque o Mesa espera o frame callback sem timeout e uma janela escondida travaria o present (o mesmo motivo do `WB_GL_VSYNC` na 7c-6).

Ordem de locks: `vk_lock` antes de `win_lock`.

## Teste

`tests/vk_basic.c`, com 48 checks:

- versão, extensões de instância e de dispositivo como um driver Windows mostra;
- `vkGet*ProcAddr`;
- instância e dispositivo;
- clear de uma imagem copiado para um buffer e lido pela CPU, e `vkCmdFillBuffer`;
- swapchain numa janela: superfície criada antes do `ShowWindow`, `currentExtent` igual à área cliente, dois quadros, resize que aparece no present, swapchain nova com `oldSwapchain`.

A saída é idêntica à do Windows 11 nativo com driver de GPU. No WSL, roda no lavapipe (Vulkan em CPU do Mesa) com superfície headless (`make test`) e também com Wayland no WSLg.

## Limites

- **Resize.** Não é atômico como no GL: o top-level não segura o present até a swapchain nova sair. Pode haver um quadro com o tamanho velho esticado. Fica para a 8b, com o DXVK no caminho.
- **Pixels.** Os de Vulkan não passam pelos pixels GDI da janela, como no GL com subsurface.
- **Z-order.** Uma janela Vulkan coberta por uma irmã fica por cima dela.
- **Superfície órfã.** A superfície de uma janela cujo top-level foi destruído fica fora da tela até ser destruída. Se o ponteiro do top-level antigo for reaproveitado, um present poderia reanexá-la ao pai errado. Isso é improvável, porque o host zera o `hwnd` da superfície no `DestroyWindow`.
- **GPU real.** Ainda não foi validado: no WSL só há o lavapipe. A validação em GPU fica para o CachyOS (D6).
