# WinBridge

Camada de compatibilidade Windows nativa para Linux, escrita em C e Assembly. Não usa Wine nem Proton e roda inteira em user space.

## Estado: fase 3 (loader no ntdll + kernel32 PE) concluída

- **Host (`winbridge`)**: faz só o papel do kernel. Mapeia as imagens (`NtMapViewOfSection`), traduz caminhos (`Z:\` vira `/`, `system32` vira as DLLs do WinBridge) e implementa os serviços `Nt*`. Boot descrito em [docs/loader.md](docs/loader.md).
- **Gate** (`src/wbcore/gate.S`): faz a transição da ABI Windows x64 para a System V. Detalhes em [docs/gate.md](docs/gate.md).
- **wbcore**: handles, eventos, mutants, semáforos, threads com TEB em `GS`, memória virtual, arquivos (abrir e ler) e sections de imagem.
- **`ntdll.dll`** (PE):
  - loader de DLLs (`LdrLoadDll`, imports, forwarders, API sets, `PEB->Ldr` com o layout real, TLS estático e callbacks, `DllMain` em ordem de dependência)
  - heap (`RtlAllocateHeap`)
  - critical sections
  - UTF-8 e UTF-16
  - stubs `Nt*` gerados do spec
- **`kernel32.dll`** (PE): threads, sync, TLS slots, memória, heap, `LoadLibrary`/`GetProcAddress`, console, UTF-8. São 87 exports, alguns encaminhados para o `ntdll` como no Windows.

## Build e testes (Linux / WSL2)

```sh
sudo apt install build-essential gcc-mingw-w64-x86-64 python3
make test              # hello, nt_basic, ldr_basic: normal e relocado, saída comparada com tests/expected/
sh tools/stress.sh 30 build/tests/ldr_basic.exe   # repete para caçar race
```

Variáveis úteis: `WB_TRACE=1`, `WB_STUBS=1`, `WB_DEBUG=1`, `WB_FORCE_RELOC=1`, `WB_ALLOW_MISSING=1` e `WB_DLL_PATH=<dir>`.

## Layout

```
spec/ntsvc.spec            fonte única dos serviços NT (ids estáveis)
tools/gen_ntsvc.py         gera stubs ntdll, .def, tabela do host, wbntapi.h
include/wb/                tipos NT/Win32, estruturas PE e do loader, compartilhados
src/loader/image.c         mapeamento de imagem PE (lado "kernel")
src/wbcore/                gate, dispatcher, objetos, sync, threads, memória, arquivos, sections, caminhos, TEB/PEB
dlls/ntdll/                ntdll.dll (PE): loader, heap, critical sections, rtl
dlls/kernel32/             kernel32.dll (PE)
tests/                     programas e DLLs Windows de teste (sem CRT)
tests/expected/            saídas de referência
docs/PLANO.md              escopo, arquitetura, roadmap, decisões
docs/compat/               raio-X dos apps-alvo (imports do Roblox Studio)
```

## Plano

Escopo, arquitetura, roadmap e decisões: [docs/PLANO.md](docs/PLANO.md). Primeiro alvo: Roblox Studio. Segundo: VS Code.

## Licença

LGPL-2.1-or-later. Ver [LICENSE](LICENSE).
