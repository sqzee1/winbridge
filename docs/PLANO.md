# WinBridge — Plano de Escopo, Arquitetura e Evolução

> Status: **aprovado** (2026-11-29). Decisões D0–D7 fechadas (seção 9). Mudanças futuras entram como novas decisões numeradas.
> O código da fase 1 (PE loader em `src/`) é uma prova de conceito: confirma que o caminho é viável, mas pode ser reestruturado pelo que for decidido aqui.

---

## 1. Visão

Executar programas Windows x86-64 (`.exe`, `.msi`) no Linux (CachyOS + Hyprland) **sem Wine, sem Proton e sem uma instalação do Windows**, por meio de uma implementação própria das interfaces do Windows, escrita em C e Assembly.

O usuário deve conseguir dar um duplo clique num `.exe` ou `.msi` no gerenciador de arquivos e o programa simplesmente abrir, como uma janela Wayland nativa.

### O que **não** é objetivo
- Escrever um kernel novo. O Linux continua cuidando de escalonamento, memória física, drivers, filesystem e segurança.
- Rodar drivers Windows (`.sys`) ou anti-cheat de kernel.
- Emular outra arquitetura (ARM e outras). Só x86-64 no host x86-64.

---

## 2. Inspiração: Impossible OS e o que muda aqui

O [Impossible OS](https://github.com/rizonesoft/impossible-os) é um sistema operacional novo, escrito do zero, em que a **API do NT é a interface nativa do kernel**. As chamadas de sistema são despachadas por uma tabela numerada (SSDT) de serviços `NtXxx`, que retornam `NTSTATUS`. Eles carregam PE32+ direto no kernel.

Estado real deles hoje, pela própria documentação: o loader mapeia o PE, mas *"um programa Windows compilado normalmente ainda não roda"*. A metade user-mode (`ntdll`, `kernel32` como DLLs) ainda não existe. O site promete mais do que a doc confirma.

| Ideia do Impossible OS | No WinBridge |
|---|---|
| NT como API nativa, via SSDT numerada e `NTSTATUS` | **Copiar a ideia**, mas implementada em user space: uma "tabela de serviços NT" dentro do processo, no lugar de uma no kernel |
| Kernel próprio, drivers próprios | **Não.** O Linux já faz isso melhor e o projeto aproveita o hardware dele de graça (RTX 2060, NVMe, Wi-Fi) |
| Loader escolhido pelos magic bytes (ELF, MZ) | Equivalente aqui: `binfmt_misc` do Linux reconhece `MZ` e chama o WinBridge |
| Validação rígida de PE com fuzzing | **Copiar** (libFuzzer no validador de PE) |
| Escada de compatibilidade em 9 níveis, score de compatibilidade no CI, contador de stubs mais chamados | **Copiar desde já**: é o que guia as prioridades |
| Contratos de ABI gerados a partir de uma única fonte, com check no build | **Copiar**: tabela de serviços e exports gerados de arquivos `.spec` |
| Ligar os imports a números de serviço | **Evitar**: cada import precisa apontar para uma função chamável de verdade |
| Syscall que só lê 4 argumentos | **Evitar**: o gate tem que suportar os argumentos na stack desde o primeiro dia |

Resumo: o Impossible OS reimplementa o Windows **inteiro, kernel incluso**. O WinBridge reimplementa só a **parte que o programa enxerga** (NT + Win32) e se apoia no Linux para o resto. É a abordagem A que você já tinha escolhido: compatibilidade em user space.

---

## 3. Escopo funcional

### 3.1 Escada de compatibilidade (o que "funcionar" significa)

Cada nível tem programas de teste concretos. Um nível só fecha quando todos os testes dele passam.

| Nível | Capacidade | Exemplo de teste |
|---|---|---|
| 1 | Programa sobe e sai com código | `ExitProcess(42)` ✅ (fase 1) |
| 2 | Console I/O | `hello.exe` sem CRT ✅ (fase 1) |
| 3 | CRT C/C++ | `printf`, `malloc`, `main(argc, argv)`, exceptions C++ (mingw e MSVC) |
| 4 | Arquivos, diretórios, ambiente | `type`, `dir`, ler/escrever em `C:\` |
| 5 | Processos, threads, sincronização, memória | `CreateThread`, `CreateProcess`, eventos, mutex, `VirtualAlloc` |
| 6 | Registro, serviços básicos do sistema | `RegOpenKeyEx`, `GetVersionEx`, ler o locale |
| 7 | GUI clássica | `MessageBox`, janela com controles comuns, Notepad-like |
| 8 | GUI completa + rede + áudio | apps com WinSock, GDI+, áudio por WASAPI |
| 9 | Gráficos 3D e mídia | jogos D3D9/11/12, Vulkan, OpenGL |
| 10 | Instalação e integração | `.msi`, instaladores NSIS/Inno, atalhos no desktop |

### 3.2 Programas-alvo (D1 ✅ produtividade)

Prioridade definida pelo usuário: **1º Roblox Studio, 2º VS Code**. Depois vêm Discord, Claude Desktop e Chrome, mais como teste de compatibilidade, porque todos já têm versão nativa para Linux.

#### Raio-X dos binários (medido nos executáveis instalados, 2026-11-29)

| App | Tecnologia | DLLs próprias | Funções de sistema importadas | Peças críticas |
|---|---|---|---|---|
| **Roblox Studio** (`version-8d7a1009c17e4ff8`, 214 MB) | Qt 5 + QtitanRibbon, MSVC, D3D11 (`d3dcompiler_47` incluso), OpenGL, WebView2 | 72, incluindo **o próprio CRT** (`ucrtbase`, `msvcp140`, `vcruntime140`) e os forwarders `api-ms-win-*` | **~1004** diretas, em 53 DLLs de sistema. Principais: kernel32 371, user32 149, advapi32 76, gdi32 57, ws2_32 48, opengl32 42 | user32/gdi32 (Qt), D3D11/DXGI → DXVK, rede (ws2_32, iphlpapi, dnsapi), cripto (crypt32, bcrypt), COM/WinRT básico, áudio (winmm, Media Foundation), **WebView2** (login e toolbox) |
| **VS Code** (`Code.exe`, 223 MB) | Electron = Chromium + Node.js linkados estaticamente | — | **~513** diretas visíveis (kernel32 410, winmm, ws2_32, crypt32, ntdll, dwrite) **+ muitas delay-load** não contadas | Multiprocesso (`CreateProcess`, named pipes, job objects), sandbox do Chromium (exige stubs de `ntdll` no formato exato), ANGLE→D3D11, DirectWrite |
| Discord, Claude Desktop | Electron | — | igual ao VS Code | mesmo pacote do VS Code: quem roda um roda os três |
| DeepSeek Harness (desktop) | provavelmente Electron ou WebView2 (**a confirmar** com o binário) | — | — | cai na trilha Chromium/WebView2 (fases 10-11) |
| Chrome | Chromium | — | igual, com o sandbox sempre ativo | sandbox completo, GPU process |

**Consequências para o plano:**
1. **Não é preciso escrever um CRT para o Studio.** Ele traz o próprio `ucrtbase`, `msvcp140` e `vcruntime140` da Microsoft, que são redistribuíveis e acompanham o app. O WinBridge precisa ser bom o bastante para esse CRT rodar em cima dele. O `msvcrt`/`ucrtbase` próprio continua necessário para programas que não trazem CRT.
2. **Electron (VS Code, Discord, Claude) vira uma trilha só**: uma vez que o Chromium roda, os três rodam. Começar com `--no-sandbox` e depois implementar o que o sandbox exige.
3. **WebView2 é Chromium.** O Studio usa WebView2 para login e algumas telas, então a trilha do Chromium também serve ao Studio. Até lá, dá para contornar: login por navegador externo e telas web desativadas.
4. O Studio é a meta mais próxima: são cerca de 1000 funções concretas e conhecidas. A lista exata vira o backlog (`docs/compat/roblox-studio.imports`).

### 3.3 Escopo condicional final: League of Legends (só com a Riot)
O LoL usa o **Riot Vanguard**, um driver de kernel que exige o kernel do Windows real, TPM e Secure Boot, e que atesta isso para os servidores da Riot. Nenhuma camada em user space roda esse driver, e fingir o ambiente seria burlar o anti-cheat.

**Regra do projeto: nenhum trabalho específico de LoL/Vanguard antes de uma autorização por escrito da Riot.** Isso inclui testes "fechados", porque rodar o cliente contornando o Vanguard já é a violação, mesmo em privado. Também queimaria a conta e a proposta.

Caminho previsto:
1. Chegar à 1.0 com resultados públicos e medidos: Roblox Studio e VS Code rodando, score de compatibilidade, benchmarks contra o Windows nativo.
2. Usar esses resultados como portfólio e abrir contato com a Riot (suporte, depois um canal de parceria ou de anti-cheat). Proposta: suporte oficial do Vanguard ao WinBridge, por exemplo um componente Linux do próprio Vanguard ou uma atestação que eles aceitem.
3. Só com o "sim" e as condições deles: criar a fase "LoL", com o que a Riot exigir.

O que já ajuda nesse caminho sem violar nada: tudo que é genérico (D3D11 via DXVK, rede, áudio, input, desempenho) e que o LoL também usaria.

### 3.4 Nunca (limite técnico ou legal, não de esforço)
- Burlar ou emular anti-cheat ou DRM de kernel (Vanguard, EAC/BattlEye em modo kernel, Denuvo de kernel) sem acordo com o dono.
- **Clientes de VPN para Windows** (Proton VPN e outros): dependem de driver de rede de kernel (WireGuard/TAP/Wintun). Use a versão nativa do Linux; o tráfego dos apps Windows passa por ela de qualquer jeito.
- Drivers `.sys` em geral, DRM de kernel.

### 3.5 Fora do escopo inicial (pode entrar em fases futuras)
- Executáveis 32 bits (WoW64): fase futura dedicada.
- .NET Framework e .NET (CLR): depende de COM, registro e muita API; fase futura.
- UWP, WinRT completo e WinUI 3: muito tardio (o Studio usa só um pedaço mínimo de WinRT, que entra na fase dele).

---

## 4. Arquitetura

### 4.1 Visão em camadas

```
┌─────────────────────────────────────────────────────────────────┐
│  Programa Windows (.exe) + DLLs dele                            │  PE, ABI Windows x64
├─────────────────────────────────────────────────────────────────┤
│  DLLs Win32 do WinBridge (compiladas como PE de verdade)        │
│  kernel32 / kernelbase / msvcrt / ucrtbase / user32 / gdi32 /   │  PE, ABI Windows x64
│  advapi32 / ws2_32 / ole32 / ...                                │  (mingw-w64, C + ASM)
├─────────────────────────────────────────────────────────────────┤
│  ntdll.dll do WinBridge (PE)                                    │
│  Rtl*, Ldr* (loader), exceções/unwind, heap, stubs Nt*          │
│        │  "gate" de serviço: eax = número, args no padrão NT    │
├────────┼────────────────────────────────────────────────────────┤
│        ▼                                                        │
│  wbcore — "kernel NT" em user space (ELF, ABI System V)         │  C + ASM
│  tabela de serviços NT · object manager · handles · memória     │
│  (VAD) · threads/TEB · sync (futex) · I/O (epoll/io_uring) ·    │
│  sinais→exceções · filesystem C:\ · registro                    │
├─────────────────────────────────────────────────────────────────┤
│  wbserver (processo separado, sob demanda, fase 6)              │  objetos entre processos:
│  eventos/mutex com nome, janelas, clipboard, registro global    │  memfd + futex
├─────────────────────────────────────────────────────────────────┤
│  Linux: syscalls, mmap, futex, epoll, memfd, Wayland, Vulkan,   │
│  PipeWire, evdev                                                │
└─────────────────────────────────────────────────────────────────┘
```

A fronteira principal é **ntdll ↔ wbcore**, e ela imita exatamente a fronteira user/kernel do Windows real. Tudo acima dela é "Windows user-mode" compilado como PE. Tudo abaixo é Linux. É a mesma divisão que o Impossible OS faz com a SSDT, só que o "kernel" aqui é uma biblioteca no próprio processo.

### 4.2 Componentes

| Componente | Linguagem | Papel |
|---|---|---|
| `winbridge` (launcher) | C | `winbridge app.exe`: reserva o espaço de endereços, mapeia `ntdll.dll` e o exe, cria o TEB/PEB e pula para `LdrInitializeThunk`. É o loader da fase 1, que vira só o bootstrap |
| `wbcore` | C + ASM | Implementa os serviços `Nt*` (cerca de 400 no Windows; começamos com uns 60). Linkado dentro do `winbridge` |
| gate de serviço | ASM | Faz a transição ABI Windows → System V, troca o contexto (GS, stack de sinais) e despacha pela tabela |
| `ntdll.dll` | C + ASM (mingw) | Loader de DLLs (`LdrLoadDll`, imports, exports, forwarders, TLS), heap, `Rtl*`, dispatcher de exceções e unwinder `.pdata`/`.xdata` |
| DLLs Win32 | C (mingw) | Toda a API documentada, chamando apenas `ntdll`, como no Windows |
| `wbserver` | C | Daemon por usuário que guarda objetos com nome compartilhados entre processos, como o `wineserver`. Só entra quando houver multiprocesso de verdade |
| `wbprefix` | C | Cria e gerencia o "C:\" (`~/.local/share/winbridge/<prefixo>/drive_c`), o registro inicial e a estrutura de pastas |
| Integração | shell/C | `binfmt_misc`, `.desktop`, MIME para `.exe`/`.msi`, PKGBUILD para CachyOS |

### 4.3 Decisões técnicas centrais (propostas)

**A. Por que as DLLs são PE de verdade (D2)**
- Programas reais chamam `GetModuleHandle`, `GetProcAddress`, leem headers de módulos, fazem hook no IAT e carregam DLLs de terceiros. Tudo isso exige DLLs que sejam PE de verdade na memória.
- O compilador mingw gera a ABI Windows nativamente: varargs, `printf`, `long` de 32 bits e SEH saem corretos sem truques.
- DLLs PE de terceiros (DXVK, VKD3D-Proton, runtimes VC++ redistribuíveis) encaixam direto.
- O Wine levou cerca de 20 anos para migrar para esse modelo. Começar nele evita a reescrita.

**B. Gate de serviço NT**
- Os stubs de `ntdll` seguem o formato do Windows: `mov r10, rcx; mov eax, <num>; call [wb_gate]`. A diferença é que, em vez de `syscall`, chamam um ponteiro que o launcher instala.
- O gate lê **todos** os argumentos, inclusive os da stack (lição do Impossible OS).
- Números de serviço gerados de `spec/ntsvc.spec`, a fonte única de verdade, com check no build.
- Futuro: programas que executam `syscall` direto (alguns jogos e protetores) são capturados por **Syscall User Dispatch** (Linux ≥ 5.11) e caem no mesmo dispatcher.

**C. Threads e TEB**
- Uma `pthread` por thread Windows, cada uma com seu TEB em `GS` (`arch_prctl`), como na fase 1.
- O host usa `FS` (glibc) e o Windows usa `GS`, então os dois não colidem.
- Stacks Windows alocadas com o tamanho pedido no PE e com guard page (`SizeOfStackReserve`/`Commit`).

**D. Memória**
- `VirtualAlloc`, reserve e commit implementados com `mmap(PROT_NONE)` + `mprotect`, mais uma árvore de regiões (VAD) para `VirtualQuery`.
- Reservar cedo as faixas que programas Windows esperam (endereços baixos, ImageBase padrão) antes que a glibc ocupe.

**E. Exceções (SEH)**
- `SIGSEGV`/`SIGILL`/`SIGFPE`/`SIGTRAP` → o handler do wbcore monta `EXCEPTION_RECORD` + `CONTEXT` → `KiUserExceptionDispatcher` no `ntdll` → handlers vetorizados → `RtlDispatchException` com unwind pela `.pdata`.
- O mesmo unwinder serve para exceções C++ (MSVC e mingw/SEH).

**F. Handles e objetos**
- Uma tabela de handles por processo, com objetos tipados e contagem de referência (File, Event, Mutex, Semaphore, Thread, Process, Section, Key, ...).
- Primitivos sobre `futex`. `WaitForMultipleObjects` implementado sobre futex ou `eventfd` + `epoll`.

**G. Filesystem**
- Letras de drive mapeadas: `C:` → prefixo e `Z:` → `/`.
- Insensibilidade a maiúsculas e minúsculas: cache de nomes por diretório (correção primeiro, depois desempenho). Opção futura: casefold do ext4/btrfs.

**H. Gráficos (D3)**
- `user32`/`gdi32` sobre um cliente Wayland próprio (`libwayland-client` + `xdg-shell`), uma `wl_surface` por janela top-level.
- Vulkan: uma `vulkan-1.dll` que passa as chamadas para o Vulkan do Linux (driver NVIDIA).
- Direct3D: usar **DXVK** (D3D9/10/11) e **VKD3D-Proton** (D3D12) como DLLs PE. Eles são independentes do Wine e só precisam de Vulkan e de janelas.
- OpenGL: `opengl32.dll` sobre EGL/Wayland.

**I. Áudio, input, rede**
- Áudio: WASAPI/`mmdevapi` → PipeWire.
- Input: mensagens de janela vindas do Wayland seat. Gamepad: XInput → evdev/SDL.
- Rede: `ws2_32` → sockets BSD do Linux.

**J. Por que não uma abordagem no kernel (B)**
- Um módulo de kernel quebra a cada atualização do kernel do CachyOS, que atualiza muito.
- Um bug derruba a máquina inteira, e o debug é muito mais difícil.
- Os ganhos possíveis (futex de múltiplos objetos, por exemplo) já existem no Linux sem precisar de módulo: `futex_waitv`, ntsync.

### 4.4 Linguagem e toolchain
- **C11 (gnu11)** para quase tudo. **Assembly** (GAS `.S`; NASM se preferir) para gate, trampolins, troca de contexto, entrada de exceções e rotinas quentes (`memcpy`).
- Host: `gcc` ou `clang`. DLLs PE: `x86_64-w64-mingw32-gcc` ou `clang --target=x86_64-w64-mingw32`.
- Sem dependência de libc dentro das DLLs PE: elas falam só com o `ntdll` (`-nostdlib`), como no Windows.
- Build: Makefile (ou Meson quando crescer) com geração de código a partir de `spec/`.

---

## 5. Roadmap

Cada fase termina com **critérios de saída mensuráveis** e uma versão publicada.

| Fase | Versão | Entrega | Critério de saída |
|---|---|---|---|
| 1 | 0.1 | PE loader no host ✅ | `hello.exe` sem CRT roda, inclusive relocado ✅ |
| 2 | 0.2 | **Fundação** ✅: gate de serviço, `spec/` + geradores, wbcore com handles, memória (VAD), threads/TEB, sync. `ntdll.dll` PE mínimo | Teste PE chama `NtWriteFile`/`NtCreateThreadEx`/`NtWaitForSingleObject` pelo gate ✅ (`tests/nt_basic.c`, 33 checks, 30/30 execuções) |
| 3 | 0.3 | **Loader PE no ntdll** ✅: `LdrLoadDll`, exports, forwarders, TLS estático e callbacks, `kernel32` PE (`kernelbase` adiado: só separar quando algum app exigir) | Exe com DLL própria (`LoadLibrary`/`GetProcAddress`) roda ✅ (`tests/ldr_basic.c`: 42 checks com saída de referência, normal e relocado, 20/20 execuções) |
| 4 | 0.4 | **Exceções + CRT** ✅: sinais→SEH, unwinder `.pdata`, `RtlUnwindEx`, `__C_specific_handler`, `PAGE_GUARD`, `msvcrt` próprio (`ucrtbase` próprio adiado: o Studio traz o dele) | Nível 3 ✅: `printf` com saída idêntica ao msvcrt, C++ `throw`/`catch` do g++, SEH no formato MSVC (tabelas escritas em ASM). O `__CxxFrameHandler` do MSVC só será validado com o Roblox Studio (não há toolchain MSVC no Linux) |
| 5 | 0.5 | **Sistema** ✅, em 3 partes: **5a** ✅ prefixo, drives, arquivos e diretórios, ambiente, hora (`KUSER_SHARED_DATA`), console, CRT de arquivos · **5b** ✅ registro (`system.reg`/`user.reg`), `advapi32` (`Reg*`, `GetUserName`), versão do Windows (`reg_basic`: 40 checks) · **5c** ✅ `CreateProcess` (filho = outro processo Linux), pipes, `DuplicateHandle`, `system`/`_popen`, `cmd.exe` próprio (`proc_basic`: 23 checks + `tests/scripts/basic.bat`) | Níveis 4-6 ✅; o `cmd.exe` próprio roda scripts `.bat` com saída idêntica à de referência |
| 6 | 0.6 | **wbserver** ✅, em 2 partes: **6a** ✅ servidor sob demanda por prefixo, eventos/mutex/semáforos com nome entre processos (mutex abandonado), seções de memória com e sem nome (`CreateFileMapping`/`MapViewOfFile`, pagefile e arquivo), espera mista local + compartilhada com `futex_waitv` (`ipc_basic`: 49 checks) · **6b** ✅ registro no servidor (todos os processos veem as mesmas chaves, só o servidor grava os hives), named pipes de bytes e de mensagens sobre socketpair (`pipe_basic`: 32 checks); o I/O overlapped dos pipes fica para quando houver APCs | Dois processos sincronizam por `CreateEvent("nome")` ✅ |
| 7 | 0.7 | **GUI** ✅ (caminho do Studio; 7d adiada), em 4 partes: **7a** ✅ `user32`/`gdi32` próprios, gerenciador de janelas no host, driver Wayland (`xdg_toplevel`, `wl_shm`, xkb) e texto FreeType sob demanda, filas por thread, `SendMessage` entre threads, timers, pintura, DCs de janela e de memória (`gui_basic`: 86 checks + `gui_demo` no WSLg) · **7b** ✅ o que o Qt usa: popups (`xdg_popup`), filhos com recorte e mouse próprio, hit-test não-cliente e moldura própria, clipboard (`wl_data_device`), cursores e ícones, monitores, props, hooks, janelas layered, regiões e clip em lista, paths e regras de preenchimento, `uxtheme`/`dwmapi` mínimos (`gui_qtlike`: 70 checks + `gui_demo7b` no WSLg) · **7c** ✅ app Qt real, DPI, `opengl32` sobre EGL e subsurfaces, em 6 passos: **7c-1** ✅ inventário de imports faltantes (`tools/missing_imports.py`) e DLLs novas mínimas (`imm32`, `ole32`, `oleaut32`, `winmm`, `shell32`, `shcore`…, `d3d11`/`dxgi` que só falham até a fase 8; [docs/compat/minidlls.md](compat/minidlls.md)) · **7c-2** ✅ CRT MSVC do Studio (`ucrtbase`, `vcruntime140`, `msvcp140`) e primeira validação do `__CxxFrameHandler` do MSVC (`qt_core`: `QString`, PCRE2, `QCoreApplication` com event dispatcher Win32 e um throw C++ atravessando frames FH4 do Qt5Core, com destrutores rodando; saída esperada gravada no Windows nativo). Também: `DllPath`/`SetDllDirectory`/`AddDllDirectory` no loader, `ThreadTimes`, `NtSignalAndWaitForSingleObject`, afinidade e grupos de CPU · **7c-3** ✅ Qt Widgets do Studio com o plugin `qwindows` (`qt_hello`: teste em C que chama as DLLs Qt pelos nomes mangled, sem toolchain MSVC; roda só se o Studio estiver instalado; janela real, clique e teclado postados, saída igual à do Windows nativo; `SPI_GETNONCLIENTMETRICS`, `DeferWindowPos`, `TranslateMessage` de teclas postadas) · **7c-4** ✅ DPI por monitor (v1 e v2, `WM_DPICHANGED`) e escala fracionária no Wayland (`wp_viewporter` + `wp_fractional_scale_v1`; awareness pelo manifesto; API de recursos no ntdll/kernel32; `dpi_basic`: 38 checks) · **7c-5** ✅ `opengl32` sobre EGL: thunk PE→host genérico `NtWbUnixCall` (reaproveitado pelo Vulkan na fase 8), 2971 funções geradas de `spec/gl.spec` (headers do Mesa), `wgl*`, pixel formats e `WGL_ARB_create_context`/`pixel_format`; framebuffer padrão em pbuffer lido no `SwapBuffers` (`gl_basic`: 39 checks em EGL surfaceless, saída igual à do Windows nativo) · **7c-6** ✅ janelas GL como `wl_subsurface` sincronizado com `wl_egl_window`, resize atômico (o primeiro quadro depois do `WM_SIZE` já tem o tamanho novo; o top-level segura o present até o quadro GL sair), DCs de janela que acompanham moves e resizes (`gl_resize`: 20 resizes, zero quadros ruins, saída igual à do Windows nativo); o `QOpenGLContext` do Qt fica sem teste, porque o viewport do Studio é D3D11 (fase 8) · **7d** adiada: controles padrão (`BUTTON`, `EDIT`, `LISTBOX`…), diálogos de template, menus completos, API de recursos (fora do caminho do Studio, que desenha tudo pelo Qt; entra quando um alvo pedir). Escopo geral: `user32`/`gdi32` sobre Wayland, mensagens, input, `uxtheme`/`dwmapi` mínimos, `opengl32` sobre EGL (desenvolvida no WSLg, D6). Requisitos: **(a)** resize sem flicker de janelas filhas com 3D (o viewport do Studio é um HWND filho com D3D): filhos como `wl_subsurface` do top-level e resize atômico (top-level, filhos e swapchain no mesmo commit sincronizado); **(b)** posição de janelas: Wayland não deixa o cliente escolher posição absoluta, então menus/popups via `xdg_popup` e, para o Hyprland, `windowrules` que mantêm flutuantes os painéis e diálogos do Studio | Nível 7: app Qt 5 de exemplo (com o CRT MSVC dele) abre janela, recebe clique e teclado; app de teste com filho estilo D3D redesenhado durante resize em loop, contando quadros ruins (meta: zero) ✅ (`qt_hello`, `gl_resize`) |
| 8 | 0.8 | **Pilha do Studio** ✅, em 6 partes: **8a** ✅ `vulkan-1.dll` próprio: 730 comandos gerados do `vk.xml` (`tools/vk_spec.py` → `spec/vk.spec` → `tools/gen_vk.py`, mesmo esquema de slots do GL via `NtWbUnixCall`), extensões filtradas para o que um driver Windows mostra (sem outras plataformas, handles Win32, fd/DRM nem structs com ponteiros de função), versão até 1.3, sem camadas, `VK_KHR_win32_surface` sobre `wl_subsurface` (ou superfície headless sem display), `currentExtent` = área cliente, `VK_SUBOPTIMAL_KHR` quando a janela muda de tamanho (`vk_basic`: 48 checks, saída igual à do Windows 11 nativo; lavapipe headless e Wayland no WSLg; [docs/vulkan.md](vulkan.md)) · **8b** ✅ DXVK 3.2 (D3D11/DXGI/D3D10/D3D9/D3D8) como DLLs PE compiladas do submódulo `third_party/dxvk`, sem patches; spec Vulkan do `vk.xml` 1.4.363; `setupapi` vazio, `D3DKMT*`/CCD não suportados, wide stdio no msvcrt, `RtlDllShutdownInProgress`; thread nova espera o criador sair do `NtCreateThreadEx` (`d3d11_basic`: 24 checks, saída igual à do Windows 11 nativo; [docs/direct3d.md](direct3d.md)) · **8c** ✅ rede: `ws2_32`/`mswsock` sobre um `\Device\Afd` próprio (ioctls privados, sockets Linux não bloqueantes e um reactor `epoll` por processo), portas de completion (`NtCreateIoCompletion` e família), `iphlpapi` (adaptadores, rotas, LUIDs, ICMP), `dnsapi` (A/AAAA), `wininet` só para o estado de conexão; resolução e interfaces pelo host via `NtWbNetInfo` (`net_basic`: 80 checks, saída igual à do Windows 11 nativo; [docs/network.md](network.md)) · **8d** ✅ cripto e TLS: `bcrypt`/`bcryptprimitives` (hashes, HMAC, RNG, PBKDF2), `crypt32` (stores com `ROOT` do bundle do host, contextos, busca, nomes, `CryptDecodeObjectEx`, base64, PFX, DPAPI), `secur32` Schannel TLS 1.0–1.2 por memory BIOs, CryptoAPI legada e `Cred*` no `advapi32`; algoritmos no OpenSSL do host via `NtWbUnixCall(WB_UNIX_CRYPTO)` (`tls_basic`: 48 checks, saída igual à do Windows 11 nativo; [docs/crypto.md](crypto.md)) · **8e** ✅ COM/WinRT mínimo: `combase` (`HSTRING`, `Ro*`, erros restritos, `Co*` como forwarders), `rpcrt4` só com UUIDs, `ole32` com strings de GUID, `CoGetApartmentType`, contexto de objeto, FTM, streams entre threads e `PropVariantClear`; sem catálogo de classes (`REGDB_E_CLASSNOTREG`) nem marshalling entre processos; `api-ms-win-core-winrt-*` → `combase` (`com_basic`: 44 checks, saída igual à do Windows 11 nativo; [docs/com.md](com.md)) · **8f** ✅ áudio: backend no host por `libpulse-simple` (PulseAudio/PipeWire/WSLg) via `NtWbUnixCall(WB_UNIX_AUDIO)`, dispositivo nulo sem servidor; `waveOut*`/`waveIn*` no `winmm`, WASAPI no `mmdevapi` (só modo compartilhado, mix format float, `AUTOCONVERTPCM`), `CoCreateInstance` real, conversor PCM do `msacm32`, `msdmo`/`mfplat`/`evr` sem pipeline (`audio_basic`: 62 checks, saída igual à do Windows 11 nativo; [docs/audio.md](audio.md)). Desenvolvida no WSL com o lavapipe (Vulkan em CPU do Mesa); a validação na GPU real fica para o CachyOS (D6) | Demo D3D11 renderiza ✅; cliente HTTPS de teste conecta ✅ |
| 9 | 0.9 | 🎯 **Roblox Studio** ✅: **9a** ✅ todos os imports do `RobloxStudioBeta.exe` resolvidos: controle de threads (suspender, contexto, APCs), waitable timers, fibers, informação do sistema e toolhelp, ACLs e SDDL, `Read`/`WriteProcessMemory`, DLLs novas `powrprof`, `shlwapi`, `dbghelp`, `gdiplus`, `comctl32` (subclassing), `winhttp` (pilha HTTP/HTTPS própria depois, sobre ws2_32 e Schannel), raw input e WinEvent no `user32` (`thread_ext`: 122 linhas, saída gravada no Windows nativo) · **9b** ✅ herança de handles: flags por handle, `bInheritHandles` e `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`, fds e referências do wbserver (`WBS_GIVE`/`WBS_TAKE`) nos mesmos valores no filho, processo pai por `pidfd`; destrava o handler do Crashpad (`inherit`: 35 checks, saída esperada escrita à mão, ainda não conferida no Windows nativo; [docs/processes.md](processes.md#herança-de-handles-fase-9b))) · **9c** ✅ Studio abre, loga (QR ou navegador externo por protocolo de URL do host), edita, salva e reabre um `.rbxl` local e roda o play-test (UDP em loopback); `connect` UDP não bloqueante imediato, popups reposicionados, registro gravado 2 s após mudar, `cmd start`, `reg.exe`; File > Exit termina (áudio sem esperar o servidor, `ExitProcess` para as outras threads antes dos detach; `exit_threads`) | Studio abre, edita e salva um place local; play-test roda. Login via navegador externo |
| 10 | 0.10 | **Trilha Chromium** ✅: job objects; `DuplicateHandle` entre processos (socket de controle por filho, `SCM_RIGHTS`) e seções `NOWRITE`; acesso concedido real; named pipes overlapped por reactor `epoll` com cancelamento; handles síncronos em `FileModeInformation`; pipe anônimo com peek e leitura de zero bytes; DirectWrite sobre FreeType/fontconfig; ANGLE→D3D11 (DXVK); TLS de DLL tardia em todas as threads; API sets por prefixo; janelas entre processos (slot de HWND e pixels em memfd pelo wbserver, o processo de GPU pinta a janela do browser); `CreateDIBSection` com seção; scancodes em `MapVirtualKey`; rastreio por processo e pilhas por `SIGPWR` ([gui.md](gui.md), [ipc.md](ipc.md), [processes.md](processes.md), [gate.md](gate.md)). Limite: composição só por software (sem swap chain num HWND de outro processo) | 🎯 **VS Code** roda com `--no-sandbox` ✅ (workbench, editor, teclado e mouse); depois Discord e Claude Desktop |
| 11 | 0.11 | **Sandbox do Chromium + WebView2**: stubs `ntdll` no formato exato, tokens restritos, `NtQueryInformationProcess` completo | Chrome com sandbox ativo; WebView2 do Studio (login e toolbox) |
| 12 | 1.0 | **Instalação e integração**: instaladores (Squirrel do Discord, Inno do VS Code, bootstrapper do Roblox), `msiexec` próprio, `binfmt_misc`, `.desktop`, PKGBUILD | Duplo clique no instalador do Roblox Studio pelo Hyprland instala e cria atalho |
| futuro | 1.x+ | WoW64 (32 bits), .NET, Syscall User Dispatch, ntsync, desempenho | por demanda |
| condicional | — | League of Legends (seção 3.3) | só depois de autorização por escrito da Riot |

Ordem guiada pelos alvos: tudo até a fase 9 é o caminho mínimo até o Roblox Studio. As fases 10 e 11 reaproveitam essa base para o Electron.

---

## 6. Qualidade, compatibilidade e medição

- **Testes com resultado de referência**: cada teste em `tests/` é um programa Windows. Ele roda no **Windows de verdade** (GitHub Actions `windows-latest`) para gravar a saída esperada, depois roda no WinBridge, e as duas saídas são comparadas. Assim o comportamento é comparado com o Windows real, não com o que achamos que o Windows faz.
- **Score de compatibilidade** por nível da escada e por DLL (funções implementadas / exportadas), publicado a cada release. O CI falha se o score cair.
- **Contador de stubs**: cada função ainda não implementada registra as chamadas, e `WB_STUBS=1` mostra as mais chamadas no fim da execução. É a lista de prioridades real.
- **Fuzzing** do validador de PE e do parser de `.pdata`/recursos (libFuzzer).
- **Sanitizers** (ASan/UBSan) no wbcore em builds de debug.
- **Lista de apps testados** (`docs/compat/`): app, versão, nível alcançado, bugs.

---

## 7. Atualizações e manutenção

- **Versionamento**: SemVer `0.<fase>.<patch>` até a 1.0. Depois `MAJOR.MINOR.PATCH`, em que MINOR = APIs novas e PATCH = correções.
- **Canais**: `main` (sempre compila e passa os testes), tags de release, e um pacote `winbridge-git` no AUR/CachyOS para quem quer o mais recente.
- **Compatibilidade de prefixo**: o prefixo (`drive_c` + registro) tem número de versão. Uma versão nova do WinBridge migra o prefixo automaticamente e guarda backup do anterior.
- **Separação de versões**: as DLLs PE do WinBridge ficam fora do prefixo (`/usr/lib/winbridge/x86_64-windows/`) e são carregadas de lá. Atualizar o pacote atualiza todos os prefixos sem copiar arquivos.
- **Changelog** gerado a partir de commits Conventional Commits (`feat:`, `fix:`).
- **Kernel do CachyOS**: só se depende de interfaces estáveis do Linux (syscalls), o que não quebra entre versões. Recursos novos (ntsync, Syscall User Dispatch) são detectados em tempo de execução, com fallback.
- **Rastreio do Windows**: o alvo é a API do Windows 10/11 x64. A versão do Windows informada ao app (`GetVersion`) é configurável por prefixo.

---

## 8. Riscos

| Risco | Mitigação |
|---|---|
| Tamanho do projeto (o Wine tem 30+ anos) | Escada de níveis, contador de stubs e reaproveitamento de DXVK/VKD3D. Fazer só o que os apps-alvo pedem |
| Comportamento não documentado do Windows | Testes de referência no Windows real (seção 6) |
| Licenças | Nunca usar código vazado da Microsoft. A licença escolhida (D4) define se dá para reaproveitar código do Wine (LGPL) |
| Desempenho de I/O e sincronização | futex/`futex_waitv`/ntsync, io_uring; medir com benchmarks próprios |
| Tempo de dev solo | Fases pequenas com entrega visível; nada de "big bang" |

### 6.1 Trilha de desempenho: aproveitar o Linux moderno (D9)

Regra: **por fora, comportamento idêntico ao Windows; por dentro, o melhor do Linux.** Nenhuma otimização muda o que o programa observa (os testes contra a saída do Windows nativo continuam valendo). Cada recurso do host entra com detecção em tempo de execução e fallback, porque o WSL2 e kernels antigos não têm tudo.

Medir antes de mudar: `tools/bench/wbbench.c` é um programa Windows sem CRT que mede, em ns por operação, o gate (`SwitchToThread`), handles, eventos locais, ping-pong entre threads, objetos com nome (wbserver), `VirtualAlloc`, arquivos pequenos e varredura de diretório. Roda igual no Windows nativo e no WinBridge (`make bench`), e a comparação entre os dois é a lista de prioridades.

| Ordem | Recurso do host | Onde entra | Ganho esperado |
|---|---|---|---|
| 1 | `ntsync` (`/dev/ntsync`, Linux 6.14+) | eventos, mutexes e semáforos, locais e com nome; WaitAll entre processos | esperas compartilhadas sem IPC com o wbserver; WaitAll misto atômico |
| 2 | `io_uring` | `ReadFile`/`WriteFile` overlapped, IOCP, `AcceptEx`/`ConnectEx` | IO assíncrono em lote, perto do modelo do IOCP |
| 3 | casefold (ext4/f2fs/bcachefs) | caminhos do prefixo | fim da busca case-insensitive manual |
| 4 | `pidfd` | handles de processo, `OpenProcess`, espera por término | sem corrida de PID reutilizado |
| 5 | Syscall User Dispatch | programas que fazem `syscall` sem a ntdll | trata syscalls diretas com custo baixo |
| 6 | `userfaultfd`, `MADV_*`, THP | `PAGE_GUARD`, commit preguiçoso, write watch, heaps grandes | menos sinais e misses de TLB |
| 7 | Landlock + seccomp | sandbox do Chromium (fase 11) | isolamento real pelo kernel |
| 8 | `wp_presentation`, `tearing-control` | present do DXVK/GL | menos latência, VRR |
| 9 | `sched_ext` / prioridades | `THREAD_PRIORITY_TIME_CRITICAL`, MMCSS (áudio, jogo) | prioridade de verdade |

Primeira medição (2026-12-01, mesmo PC; WinBridge no WSL2 com kernel 6.6, sem `ntsync`; arquivos com o prefixo no ext4; no Windows o Defender pesa nos arquivos):

| Benchmark (ns/op) | Windows 11 | WinBridge | Leitura |
|---|---|---|---|
| `SwitchToThread` (gate) | 1216 | 1237 | gate já no nível do Windows |
| `CreateEvent`+`Close` | 2364 | 457 | objetos locais mais rápidos que no Windows |
| `SetEvent`+`Wait` | 1673 | 466 | idem |
| ping-pong entre threads | 44728 | 109560 | despertar 2,4× mais lento: alvo do `ntsync`/futex direto |
| `CreateEvent` com nome | 9872 | 267857 | 27× mais lento: ida e volta ao wbserver, alvo nº 1 (`ntsync`) |
| `SetEvent`+`Wait` com nome | 1754 | 225431 | 128× mais lento: idem |
| `VirtualAlloc`+`Free` 64K | 10289 | 36479 | 3,5×: VAD e `mmap` por chamada |
| `QueryPerformanceCounter` | 30 | 107 | 3,6×: ler o TSC na ntdll em vez de `clock_gettime` |
| `GetFileAttributes` (existe) | 160632 | 44168 | mais rápido |
| `GetFileAttributes` (não existe, 2000 arquivos na pasta) | 103036 | 1499498 | 15×: varredura case-insensitive da pasta, alvo do casefold |
| `FindFirst`/`Next` por entrada | 1603 | 11854 | 7×: cache de nomes do prefixo |

Prioridades confirmadas pela medição: objetos com nome (`ntsync`), lookup de nome inexistente (casefold), despertar entre threads, `VirtualAlloc`, QPC.

Internamente: locks finos na tabela de handles e no VAD, serviços triviais resolvidos na ntdll sem entrar no gate (como o Windows faz com `KUSER_SHARED_DATA`), cache de nomes do prefixo e tracepoints (`perf`/USDT) no gate. A trilha corre em paralelo às fases de alvos e não as bloqueia.

---

## 9. Decisões

| ID | Decisão | Recomendação | Status |
|---|---|---|---|
| D0 | User space (A) × kernel (B) | A | ✅ decidido (mensagem inicial) |
| D1 | Público-alvo de programas | Produtividade: Roblox Studio > VS Code > Electron > Chrome | ✅ decidido (2026-11-29) |
| D2 | DLLs como PE de verdade × funções dentro do host | PE de verdade | ✅ decidido (2026-11-29) |
| D3 | Direct3D: DXVK/VKD3D × próprio × depois | DXVK/VKD3D | ✅ decidido (2026-11-29) |
| D4 | Licença | LGPL-2.1-or-later | ✅ decidido (2026-11-29) |
| D5 | Nome do projeto e do repo | `winbridge` (falta renomear a pasta/repo, hoje `CachyOS`) | ✅ decidido (2026-11-29) |
| D6 | CachyOS no disco D agora × WSL2 | WSL2 até a fase 7 inclusive: a GUI é feita no **WSLg** (compositor Wayland do WSL, `$WAYLAND_DISPLAY`), com as janelas aparecendo no desktop do Windows. O CachyOS (Hyprland, RTX 2060 com Vulkan nativo) entra em dual boot durante a 7c: o desenvolvimento segue no WSLg e cada parte da 7b/7c é validada também num compositor de verdade (o WSLg tem defeitos próprios de resize, como o buraco ao puxar a borda esquerda, que o Wine também mostra). A partir da fase 8, quando Vulkan/DXVK exigem a GPU real, o CachyOS vira o ambiente principal | ✅ revisado (2026-11-30; antes: migração só no início da fase 8; antes disso: instalar o CachyOS antes da fase 7) |
| D7 | Assembler | GAS (`.S`) | ✅ decidido (2026-11-29) |
| D8 | Versão informada aos programas | 10.0.19045 para todos (no Windows real, exes sem manifesto recebem 6.2; ler manifestos exige a API de recursos). Assim apps que exigem Windows 10 não recusam rodar | ✅ decidido (2026-11-29) |
| D9 | Desempenho: imitar o Windows por dentro × usar o Linux moderno | Linux moderno por dentro (`ntsync`, `io_uring`, casefold, `pidfd`…), com fallback e sem mudar o comportamento observável; medir com `tools/bench` antes (seção 6.1) | ✅ decidido (2026-12-01) |
