# WinBridge

Camada de compatibilidade Windows nativa para Linux, escrita em C e Assembly. Não usa Wine nem Proton e roda inteira em user space.

## Estado: fase 2 (fundação NT) concluída

- **Loader** (host): mapeia PE32+ x86-64, aplica relocations, lê a tabela de exports (incluindo forwarders), carrega sob demanda as DLLs PE do WinBridge e aplica a proteção de memória de cada seção.
- **`ntdll.dll`** (PE de verdade, compilado com mingw): stubs `Nt*`/`Zw*` gerados a partir de `spec/ntsvc.spec`, que entram no host pelo gate.
- **Gate** (`src/wbcore/gate.S`): faz a transição da ABI Windows x64 para a System V, preservando os registradores que o Windows exige. Detalhes em [docs/gate.md](docs/gate.md).
- **wbcore**, o "kernel NT" em user space:
  - tabela de handles
  - eventos, mutants e semáforos, com `WaitForSingle`/`MultipleObjects` e timeouts
  - threads, com um TEB em `GS` para cada uma, criação suspensa e resume
  - memória virtual: reserve, commit, decommit, release, protect e query
  - I/O síncrono em handles de arquivo
- Ainda existe uma fatia de `kernel32` no host (`src/win32/`). Na fase 3 ela vira uma DLL PE.

## Build e testes (Linux / WSL2)

```sh
sudo apt install build-essential gcc-mingw-w64-x86-64 python3
make test              # hello.exe + nt_basic.exe, normal e relocado
sh tools/stress.sh 30  # repete o teste NT para caçar race
```

Variáveis úteis: `WB_TRACE=1`, `WB_STUBS=1`, `WB_DEBUG=1`, `WB_FORCE_RELOC=1`, `WB_ALLOW_MISSING=1` e `WB_DLL_PATH=<dir>`.

## Layout

```
spec/ntsvc.spec            fonte única dos serviços NT (ids estáveis)
tools/gen_ntsvc.py         gera stubs ntdll, .def, tabela do host, wbntapi.h
include/wb/nttypes.h       tipos NT compartilhados entre host e PE
src/loader/                loader PE (bootstrap)
src/wbcore/                gate, dispatcher, objetos, sync, threads, memória, arquivos, TEB/PEB
src/win32/                 kernel32 provisório no host (até a fase 3)
dlls/ntdll/                ntdll.dll (PE)
tests/                     programas Windows de teste (sem CRT)
docs/PLANO.md              escopo, arquitetura, roadmap, decisões
docs/compat/               raio-X dos apps-alvo (imports do Roblox Studio)
```

## Plano

Escopo, arquitetura, roadmap e decisões: [docs/PLANO.md](docs/PLANO.md). Primeiro alvo: Roblox Studio. Segundo: VS Code.

## Licença

LGPL-2.1-or-later. Ver [LICENSE](LICENSE).
