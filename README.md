# WinBridge

Camada de compatibilidade Windows nativa para Linux, escrita em C e Assembly. Não usa Wine nem Proton e roda inteira em user space.

## Estado: fase 1 (PE loader)

- Carrega PE32+ x86-64: valida os headers, mapeia o `SizeOfImage` no `ImageBase` (ou em outro endereço, aplicando relocations), copia as seções e aplica `mprotect` por seção.
- Resolve os imports contra DLLs internas (`src/win32/`). Por enquanto existe só `kernel32` com: `GetStdHandle`, `WriteFile`, `ExitProcess`, `GetLastError`, `SetLastError`.
- Cria um TEB e um PEB mínimos e aponta o `GS` para o TEB (`arch_prctl`). O código Windows lê `gs:[0x30]` e `gs:[0x60]` como no Windows real.
- Entra no executável por `call_entry.S`, seguindo a ABI Microsoft x64 (`rcx` = PEB, 32 bytes de shadow space, stack alinhada em 16).

## Build (Linux / WSL2)

```sh
sudo apt install build-essential gcc-mingw-w64-x86-64
make test
```

Variáveis úteis:
- `WB_DEBUG=1`: mostra onde a imagem foi mapeada.
- `WB_ALLOW_MISSING=1`: carrega mesmo com imports faltando. Se o programa chamar um deles, aborta.

## Layout

```
src/pe.h                   estruturas PE/COFF
src/loader.c               mapeamento, relocations, imports, proteções
src/nt/teb.c               TEB/PEB + GS
src/arch/x86_64/*.S        transições de ABI
src/win32/exports.c        tabela de DLLs internas
src/win32/kernel32.c       implementação de kernel32
tests/*.c                  programas Windows de teste (sem CRT)
```

## Plano

Escopo, arquitetura, roadmap e decisões: [docs/PLANO.md](docs/PLANO.md). Primeiro alvo: Roblox Studio. Segundo: VS Code.

## Licença

LGPL-2.1-or-later. Ver [LICENSE](LICENSE).
