# Direct3D (fase 8b)

Direct3D 8 a 11 e DXGI vêm do DXVK 3.2, compilado do fonte como DLLs PE e sem patches. O DXVK traduz D3D para Vulkan dentro do processo Windows; o Vulkan sai do `vulkan-1.dll` próprio ([vulkan.md](vulkan.md)). Nada aqui é específico do WinBridge: são as mesmas DLLs que rodariam num Windows com driver Vulkan.

## Build

O fonte é o submódulo `third_party/dxvk` (tag `v3.2`, com os submódulos dele: Vulkan-Headers, SPIRV-Headers, libdisplay-info). O Makefile chama o meson com o cross file do próprio DXVK (`build-win64.txt`) e copia as DLLs e as import libs:

| Variável | Padrão | Uso |
|---|---|---|
| `DXVK_SRC` | `third_party/dxvk` | onde está o fonte |
| `DXVK_BUILD` | `build/dxvk` | diretório do meson/ninja |
| `DXVK_JOBS` | `3` | jobs do ninja; cada um passa de 1 GB de RAM |

Saem `d3d11`, `dxgi`, `d3d10core`, `d3d9` e `d3d8` em `build/lib/x86_64-windows`, e `libd3d11.a`/`libdxgi.a`… em `build/lib`. Sem o submódulo, `d3d11` e `dxgi` voltam a ser os placeholders que falham ([compat/minidlls.md](compat/minidlls.md)).

No WSL, compilar em `/mnt/d` é lento e com `-j16` esgota a memória. Mais rápido: copiar o fonte para o disco Linux e apontar as duas variáveis para lá:

```sh
make DXVK_SRC=$HOME/wb-dxvk/src DXVK_BUILD=$HOME/wb-dxvk/build
```

O primeiro build leva uns 10 minutos com `-j3`.

## O que o DXVK pediu ao sistema

`tools/missing_imports.py -l -d build/lib/x86_64-windows/{d3d11,dxgi,d3d9}.dll` dá zero. Para chegar lá:

| DLL | Adicionado | Comportamento |
|---|---|---|
| `ntdll` | `RtlDllShutdownInProgress` | verdadeiro durante os `DLL_PROCESS_DETACH` da saída. O DXVK busca por `GetProcAddress` e chama sem checar |
| `msvcrt` | `_wfopen(_s)`, `fputwc`/`getwc`/`ungetwc`, `fwprintf`, `wcsftime`, `strxfrm`, `wcsxfrm`, `wcscoll`, `_filelengthi64` (`wide.c`) | o libstdc++ estático usa. Caracteres largos entram e saem como UTF-8; locale "C" |
| `gdi32` | 20 funções `D3DKMT*` (`d3dkmt.c`) | `STATUS_NOT_SUPPORTED`: não há kernel gráfico do Windows |
| `user32` | `GetDisplayConfigBufferSizes`, `QueryDisplayConfig`, `DisplayConfigGetDeviceInfo`; `EnumDisplayDevicesA` | CCD dá `ERROR_NOT_SUPPORTED`; o DXGI cai para os monitores do GDI |
| `setupapi` | DLL nova | conjunto de dispositivos sempre vazio |
| `advapi32` | `AllocateLocallyUniqueId`, `RegNotifyChangeKeyValue` | LUID de um contador; a notificação é aceita e nunca dispara |
| `kernel32` | `ProcessIdToSessionId` | sessão 1 |
| `version` | as versões ANSI (`GetFileVersionInfo*A`, `VerQueryValueA`) | o texto ANSI vai para a segunda metade do bloco, como no Windows |

## Comportamentos do Windows que o DXVK assume

- **Extensões Vulkan recentes.** O DXVK 3.2 exige Vulkan 1.3 e `VK_KHR_load_store_op_none`. O spec do `vulkan-1.dll` vem do `vk.xml` 1.4.363 que acompanha o DXVK; o do Ubuntu 24.04 não tinha a extensão e o adaptador era descartado ("No adapters found").
- **Quem roda primeiro depois de `CreateThread`.** O `DxvkSubmissionQueue` cria as threads na lista de inicialização do construtor, antes de inicializar `m_submissionTimeout`; a thread de término lê o valor na primeira volta. No Windows a thread nova passa pelo `LdrInitializeThunk` e pelos `DLL_THREAD_ATTACH` antes da rotina, e o construtor sempre termina antes. No WinBridge a thread nova chegava antes, lia 0, e o primeiro `vkWaitSemaphores` dava `VK_TIMEOUT` ("GPU likely hung", device perdido). Agora a thread nova só entra na rotina depois que o criador voltou do `NtCreateThreadEx` ([processes.md](processes.md)).

## Teste

`tests/d3d11_basic.c` (24 checks): fábrica DXGI, adaptador, `D3D11CreateDevice` 11_x, suporte de formato, clear de uma textura lido por uma staging, VS/PS (`d3d11_basic.hlsl`, bytecode pré-compilado em `d3d11_basic_shaders.h` com o `d3dcompiler_47` do Windows) desenhando com constant buffer, swapchain flip-discard numa janela, `Present`, `ResizeBuffers` e a liberação do device. A saída é idêntica no Windows 11 nativo (o `d3d11.dll` do sistema) e no WinBridge (lavapipe, headless e relocado). O `make test` passa `DXVK_LOG_LEVEL=none` para o DXVK não deixar `.log` na pasta.

## lavapipe

No lavapipe (WSL sem GPU) o desfragmentador de memória do DXVK derrubou o Studio ao abrir o Baseplate na fase 9c. Não se reproduziu mais depois (place salvo aberto 5 min sem o contorno); se voltar a acontecer: `WB_ENV_DXVK_CONFIG="dxvk.enableMemoryDefrag = False"`.

## Limites

- Sem D3DKMT nem CCD: nada de contadores de memória de vídeo pelo kernel, HDR ou topologia de monitores pelo `QueryDisplayConfig`.
- `RegNotifyChangeKeyValue` nunca sinaliza; `ungetwc` só devolve ASCII.
- Validado só no lavapipe (CPU). GPU real e desempenho ficam para o CachyOS (D6).
- D3D12 (VKD3D-Proton) não faz parte da 8b.
