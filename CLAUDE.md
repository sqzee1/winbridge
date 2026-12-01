# WinBridge — guia rápido para sessões novas

Camada de compatibilidade Windows própria para Linux, em C e Assembly (GAS), user space. **Não usa Wine nem Proton** (o Wine serve só como referência de comportamento, nunca para copiar código). Licença LGPL-2.1-or-later. A pasta ainda se chama `CachyOS`; o projeto é `winbridge`.

Responda em pt-BR. Estado atual e próxima fase: topo do [README.md](README.md) e a tabela de fases em [docs/PLANO.md](docs/PLANO.md) (seção de fases e decisões D0–D8). Leia só a parte de que precisar.

## Mapa

| Onde | O que é |
|---|---|
| `src/main.c` | launcher `winbridge`: reserva o espaço de endereços, mapeia ntdll e o exe, cria TEB/PEB, pula para `LdrInitializeThunk`. Também `--server` (wbserver) e o boot de processos filhos |
| `src/loader/` | mapeamento de imagens PE no host |
| `src/wbcore/` | o "kernel": implementação dos serviços `Nt*` |
| `src/wbcore/gate.S`, `call_entry.S` | transição ABI Windows x64 → System V (preserva rdi, rsi, xmm6–15) |
| `src/wbcore/dispatch.c` | tabela de serviços (gerada do spec) |
| `src/wbcore/object.c`, `sync.c`, `thread.c`, `teb.c` | handles, objetos, espera, threads com TEB em GS |
| `src/wbcore/memory.c`, `section.c` | memória virtual (VAD), sections (memfd para nomeadas) |
| `src/wbcore/file.c`, `path.c`, `prefix.c`, `pipe.c` | arquivos, tradução de caminhos (case-insensitive, dosdevices), prefixo, pipes |
| `src/wbcore/process.c`, `inherit.c`, `signal.c`, `kuser.c` | processos, herança de handles, sinais → SEH, `KUSER_SHARED_DATA` |
| `src/wbcore/thread_ctl.c`, `timer.c`, `sysinfo.c` | suspender/contexto/APCs, waitable timers, informação do sistema; fibers e toolhelp em `dlls/kernel32/thread_ext.c` |
| `src/wbcore/registry*.c`, `server*.c` | registro e wbserver (objetos nomeados entre processos via SCM_RIGHTS) |
| `src/wbcore/sock.c`, `iocp.c`, `netinfo.c`, `include/wb/afd.h` | sockets (`\Device\Afd` + ioctls privados, reactor epoll), portas de completion, info de rede do host; DLLs em `dlls/ws2_32`, `iphlpapi`, `dnsapi`, `mswsock` |
| `src/wbcore/crypto.c`, `include/wb/cryptinfo.h` | cripto no host (OpenSSL por dlopen: RNG, hash, PKCS#12, TLS por memory BIOs); DLLs em `dlls/bcrypt`, `crypt32`, `secur32` (Schannel), `advapi32/crypt.c` |
| `dlls/combase/`, `dlls/ole32/com.c`, `dlls/rpcrt4/` | WinRT base (`HSTRING`, `Ro*`), runtime COM em processo (FTM, streams entre threads, `CoCreateInstance`), UUIDs |
| `src/wbcore/audio.c`, `include/wb/audioinfo.h` | áudio no host (`libpulse-simple` por dlopen, dispositivo nulo); DLLs em `dlls/winmm/wave.c`, `mmdevapi` (WASAPI), `msacm32`, `msdmo`, `mfplat`, `evr` |
| `dlls/shell32/exec.c`, `src/wbcore/shellopen.c` | `ShellExecute*` (HKCR, protocolos) e URLs abertas no navegador do host |
| `src/wbcore/window.c`, `win_*.c` | gerenciador de janelas (papel do win32k) |
| `src/gui/` | driver Wayland `winbridge-gui.so` (xdg_toplevel, wl_shm, xkb, FreeType, EGL, Vulkan) |
| `spec/vk.spec`, `dlls/vulkan-1/`, `src/wbcore/win_vk.c` | Vulkan: comandos gerados do `vk.xml` (`tools/vk_spec.py`, `tools/gen_vk.py`), WSI no host |
| `third_party/dxvk` | submódulo DXVK 3.2: d3d11/dxgi/d3d10core/d3d9/d3d8, compilado sem patches pelo Makefile (`DXVK_SRC`, `DXVK_BUILD`, `DXVK_JOBS`) |
| `dlls/advapi32/acl.c` | ACLs, descritores de segurança, SDDL |
| `dlls/<nome>/` | DLLs PE reais compiladas com mingw. O `<nome>.def` é a lista de exports (linhas `X = ntdll.Y` são forwarders) |
| `include/wb/` | tipos e structs compartilhados entre host e DLLs (`nttypes.h`, `wintypes.h`, `pe.h`, `context.h`…) |
| `spec/ntsvc.spec` | **fonte única** dos serviços Nt*; `tools/gen_ntsvc.py` gera stubs do ntdll e a tabela do wbcore |
| `programs/cmd/`, `programs/reg/` | `cmd.exe` (com `start`) e `reg.exe` próprios |
| `tests/*.c` | programas de teste Windows; saída esperada byte a byte em `tests/expected/<nome>.out` |
| `tools/` | gerador, `missing_imports.py` / `pe-imports.sh` (imports que faltam num exe), scripts de stress, `register-url-protocol.sh` (protocolo de URL do host para um exe no prefixo) |
| `docs/` | um assunto por arquivo: `gate`, `loader`, `exceptions`, `filesystem`, `registry`, `processes`, `ipc`, `gui`, `vulkan`, `direct3d`, `network`, `crypto`, `com`, `audio`, `compat/` |

## Receitas de busca

- Função Win32 `X`: `grep -rn "X" dlls/*/*.def` para achar a DLL, depois o `.c` da mesma pasta.
- Serviço NT novo: adicionar em `spec/ntsvc.spec`, implementar no `src/wbcore/` correspondente. Os stubs saem do gerador no build.
- Comportamento de um subsistema: ler o `docs/<assunto>.md` antes do código.
- O que um exe real precisa: `tools/missing_imports.py` ou `tools/pe-imports.sh`.

## Build e testes (WSL2 Ubuntu-24.04)

```sh
wsl -d Ubuntu-24.04 --cd /mnt/d/UserData/Documents/GitHub/CachyOS -- make -j$(nproc)
wsl -d Ubuntu-24.04 --cd /mnt/d/UserData/Documents/GitHub/CachyOS -- make test
```

`make test` roda cada teste em modo normal e relocado (`WB_FORCE_RELOC=1`) com `WB_NO_DISPLAY=1`, compara com `tests/expected/` e roda os `.bat` de `tests/scripts/` no `cmd.exe` próprio. Teste novo: `tests/<nome>.c` + `tests/expected/<nome>.out` exato.

## Regras

- Decisões D0–D8 no `docs/PLANO.md` valem até serem revisadas lá (DLLs PE reais, gate de serviço, DXVK/VKD3D para Direct3D, GAS, Windows 10.0.19045 para todos).
- Alvos em ordem: Roblox Studio, VS Code, Electron (Discord, Claude), Chrome.
- **League of Legends / Vanguard:** nenhum trabalho específico (nem teste) antes de autorização escrita da Riot. Nunca contornar anti-cheat.
- Git: remote `origin` no GitHub. Push depois de cada commit; branch para trabalho arriscado ou paralelo. Várias sessões podem editar a mesma pasta: commite só o que você mudou.
- Ao fechar uma fase, atualizar o topo do README, a tabela do PLANO e o `docs/` do assunto.
