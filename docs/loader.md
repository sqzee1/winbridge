# Como um programa sobe no WinBridge

A divisão de responsabilidades é a mesma do Windows: o "kernel" (host) só mapeia imagens, e quem carrega DLLs é o `ntdll`, em user mode.

```
winbridge (host, ELF)                         ntdll.dll (PE)                    kernel32.dll / DLLs (PE)
──────────────────────                        ──────────────                    ────────────────────────
mapeia ntdll.dll (reloca se preciso)
liga __wb_gate, __wb_config
mapeia o exe (sem imports, sem reloc)
monta PEB + parâmetros (Z:\..., cmdline)
TEB da thread principal
call LdrInitializeThunk(PEB) ──────────────►  cria o heap do processo
                                              loader lock, PEB->Ldr
                                              reloca o exe se não está na base
                                              resolve os imports do exe:
                                                NtOpenFile + NtCreateSection
                                                + NtMapViewOfSection  ◄── host mapeia
                                                reloca, resolve os imports da DLL
                                              TLS estático da thread principal
                                              DllMain(PROCESS_ATTACH) em ordem ───► DllMain de cada DLL
                                              callbacks TLS do exe
                                              entry(PEB) do exe ─────────────────► programa roda
                                              RtlExitUserThread / RtlExitUserProcess
```

## Busca de DLL (`ldr.c: load_internal`)

1. **API sets:** uma tabela por prefixo em `dlls/ntdll/ldr.c`: `api-ms-win-crt-*` vira `ucrtbase.dll`, `kernelbase.dll` vira `kernel32.dll` (o nosso kernel32 faz os dois papéis), os conjuntos de WinRT/COM vão para `combase`, os `downlevel-*` e alguns `core-*` para a DLL dona (`advapi32`, `shell32`, `user32`, `shlwapi`, `version`…), e o resto de `api-ms-win-*` para `kernel32.dll`. Não é o ApiSetMap do Windows, só o que os alvos pedem.
2. **Já carregada**, procurada pelo nome base sem diferenciar maiúsculas.
3. **DllPath do `LdrLoadDll`**, uma lista separada por `;`, pulada para as KnownDLLs. O kernel32 monta essa lista em `LoadLibraryExW`: primeiro o diretório da própria DLL (com `LOAD_WITH_ALTERED_SEARCH_PATH` ou `LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR`), depois o `SetDllDirectoryW` e as entradas do `AddDllDirectory`. Assim, o Qt5Core do Studio acha o `ucrtbase`/`vcruntime140` da pasta dele.
4. **Diretório do exe**, exceto para `ntdll`, `kernel32` e `kernelbase` (as "KnownDLLs").
5. **`C:\windows\system32\`**, que o host traduz para `build/lib/x86_64-windows/`.

## Namespace de arquivos (fase 3)

| Caminho NT | Linux |
|---|---|
| `\??\Z:\home\x\app.exe` | `/home/x/app.exe` |
| `\??\C:\windows\system32\kernel32.dll` | `<winbridge>/lib/x86_64-windows/kernel32.dll` |
| outros `C:\...` | ainda não existe (fase 5: prefixo `drive_c`) |

## Threads

Toda thread nova entra em `ntdll!RtlUserThreadStart(start, arg)`, que aloca o TEB e os blocos de TLS estático, chama `DLL_THREAD_ATTACH` e depois a rotina do programa. Na saída, `RtlExitUserThread` chama `DLL_THREAD_DETACH`, libera o TLS e chama `NtTerminateThread`.

## Limitações conhecidas

- Uma DLL com TLS estático carregada em tempo de execução dá um bloco a toda thread viva, como o Windows (fase 10: os callbacks de TLS do ANGLE rodam no detach de threads que já existiam).
- `FreeLibrary` não solta as referências que a DLL mantém nas suas dependências.
- `DllMain` que retorna `FALSE` faz o carregamento falhar, mas a DLL continua mapeada.
- Um `TlsAlloc` limpa o slot só na thread que chamou.
- Ainda faltam `LOAD_LIBRARY_AS_DATAFILE` (recursos) e o ApiSetMap real.
