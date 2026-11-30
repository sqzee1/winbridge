# WinBridge

Camada de compatibilidade Windows nativa para Linux, escrita em C e Assembly. Não usa Wine nem Proton e roda inteira em user space.

## Estado: fases 5a e 5b concluídas (sistema de arquivos, ambiente, hora, registro)

Programas Windows enxergam uma máquina Windows: um `C:\` no prefixo (`~/.local/share/winbridge/default`), o `Z:\` com o Linux inteiro, nomes sem diferenciar maiúsculas, a API de arquivos completa (`CreateFile`, `FindFirstFile`, `MoveFile`…), variáveis de ambiente, hora pelo `KUSER_SHARED_DATA`, console, e `fopen`/`stat`/`time` no CRT. Detalhes em [docs/filesystem.md](docs/filesystem.md).

O **registro** fica em `system.reg`/`user.reg` no prefixo e é acessado pelo `advapi32.dll` próprio (`Reg*`, `GetUserName`). Os programas veem o Windows 10 build 19045. Detalhes em [docs/registry.md](docs/registry.md). Ainda falta a 5c (processos, pipes, `cmd.exe`).

### Fase 4: exceções + CRT

Programas C e C++ comuns, compilados com o toolchain mingw-w64 normal, rodam: `printf`, `malloc`, `atexit`, `throw`/`catch`. Novidades da fase 4:
- **Exceções:** sinais do Linux viram exceções Windows (SEH), com unwinder da `.pdata`, `RtlUnwindEx`, `__C_specific_handler`, handlers vetorizados e `PAGE_GUARD`. Detalhes em [docs/exceptions.md](docs/exceptions.md).
- **`msvcrt.dll`** (PE, próprio): inicialização do CRT, `printf` com conversão exata de `double` e as regras do msvcrt, heap, strings, `ctype`, conversões, `stdio` em modo texto (`\r\n`), `setjmp`/`longjmp`, `atexit` e sinais.

### Fases anteriores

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
sudo apt install build-essential gcc-mingw-w64-x86-64 g++-mingw-w64-x86-64 python3
make test              # 9 testes, normal e relocado, saída comparada byte a byte com tests/expected/ (prefixo em build/prefix)
sh tools/pe-imports.sh programa.exe               # o que um exe precisa das DLLs do WinBridge
sh tools/stress.sh 30 build/tests/ldr_basic.exe   # repete para caçar race
```

Variáveis úteis: `WB_PREFIX=<dir>`, `WB_ENV_<NOME>=valor`, `WB_TRACE=1`, `WB_STUBS=1`, `WB_DEBUG=1`, `WB_FORCE_RELOC=1`, `WB_ALLOW_MISSING=1` e `WB_DLL_PATH=<dir>`.

## Layout

```
spec/ntsvc.spec            fonte única dos serviços NT (ids estáveis)
tools/gen_ntsvc.py         gera stubs ntdll, .def, tabela do host, wbntapi.h
include/wb/                tipos NT/Win32, estruturas PE e do loader, compartilhados
src/loader/image.c         mapeamento de imagem PE (lado "kernel")
src/wbcore/                gate, dispatcher, objetos, sync, threads, memória, arquivos, sections, caminhos, TEB/PEB
dlls/ntdll/                ntdll.dll (PE): loader, heap, critical sections, rtl
dlls/kernel32/             kernel32.dll (PE)
dlls/msvcrt/               msvcrt.dll (PE): CRT do Windows clássico
dlls/advapi32/             advapi32.dll (PE): registro, nome do usuário
tests/                     programas e DLLs Windows de teste (sem CRT)
tests/expected/            saídas de referência
docs/PLANO.md              escopo, arquitetura, roadmap, decisões
docs/compat/               raio-X dos apps-alvo (imports do Roblox Studio)
```

## Plano

Escopo, arquitetura, roadmap e decisões: [docs/PLANO.md](docs/PLANO.md). Primeiro alvo: Roblox Studio. Segundo: VS Code.

## Licença

LGPL-2.1-or-later. Ver [LICENSE](LICENSE).
