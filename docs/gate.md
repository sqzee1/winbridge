# O gate de serviços NT

A fronteira entre o "Windows user-mode" (DLLs PE) e o `wbcore` (Linux). Equivale à instrução `syscall` do Windows real.

## Caminho de uma chamada

```
programa.exe                     ntdll.dll (PE)                     winbridge (ELF)
─────────────                    ──────────────                     ───────────────
call [IAT NtWriteFile] ───────►  NtWriteFile:                       wb_gate_entry (gate.S)
                                   mov r10, rcx                       salva rdi, rsi, xmm6-15
                                   mov eax, 1          ──jmp──►       regargs[4] = r10,rdx,r8,r9
                                   jmp [__wb_gate]                    stackargs = rsp_entrada+0x28
                                                                      call wb_dispatch (dispatch.c)
                                                                        tabela[eax] → svc_NtWriteFile
                                                                          desempacota a[0..8]
                                                                          → wb_NtWriteFile(...) (file.c)
◄──────────────────────────────── ret (eax = NTSTATUS) ◄──────────── restaura e ret
```

## Regras

- **`jmp`, não `call`**, no stub. Assim o gate encontra a stack exatamente como o kernel do Windows encontraria depois do `syscall`: argumento 5 em `[rsp+0x28]`, 6 em `[rsp+0x30]`, e assim por diante.
- **Todos os argumentos são lidos**, de acordo com o número declarado no spec. É o erro do Impossible OS que evitamos.
- **Registradores:** o Windows considera `rdi`, `rsi` e `xmm6-15` não voláteis, e o Linux não. O gate salva esses. `rbx`, `rbp` e `r12-r15` já são preservados nas duas ABIs. O teste `gate preserves ...` em `tests/nt_basic.c` verifica isso.
- **Argumentos de 32 bits** (`ULONG`, `BOOLEAN`) chegam com lixo na metade de cima, como no Windows. O wrapper gerado faz o cast para o tipo declarado.
- **Números de serviço são ABI.** Eles ficam fixos em `spec/ntsvc.spec`: nunca renumerar, só acrescentar.

## Acrescentar um serviço

1. Adicione uma linha em `spec/ntsvc.spec`, com o próximo id, `impl` ou `stub`, e a assinatura.
2. `stub`: pronto. O serviço retorna `STATUS_NOT_IMPLEMENTED` e é contado (`WB_STUBS=1` lista no fim).
3. `impl`: escreva `NTSTATUS wb_<Nome>(...)` em `src/wbcore/` com exatamente os mesmos parâmetros. Se a assinatura divergir, o build quebra.
4. O `make` regenera os stubs do `ntdll`, o `.def`, a tabela do host e o `wbntapi.h`.

## Depuração

- `WB_TRACE=1`: loga cada chamada com os argumentos e o status de retorno, numa linha `[gate TID SS.mmm] Nome(args) = status "nome do objeto"` escrita de uma vez (processos e threads não se misturam no meio da linha).
- `WB_TRACE=fail`: só as chamadas com status de erro. `WB_TRACE=main`: só a thread principal, com uma linha `> Nome(...)` antes de cada chamada (mostra onde ela parou).
- `WB_TRACE_ONLY=<texto>`: rastreia só os filhos cuja linha de comando contém o texto (`gpu-process`, `NodeService`…); `@first`, só o primeiro processo.
- Com `WB_DEBUG`, um `SIGPWR` mandado a uma thread (`tgkill`) imprime se ela está num serviço, os argumentos e os endereços de retorno Windows da pilha como `dll+offset` (nome tirado do diretório de exports, varredura limitada pelo `StackLimit`/`StackBase` do TEB). Serve para achar onde um processo multiprocesso travou sem depurador.
- `WB_STUBS=1`: loga chamadas a serviços ainda não implementados e, ao sair, mostra o ranking das mais chamadas.
- `WB_DEBUG=1`: mostra onde cada imagem PE foi mapeada.
- `WB_FPS=1`: a cada 2 s, quadros por segundo de cada swapchain Vulkan e janela GL (quanto o present bloqueia, o maior intervalo), apresentações GDI por segundo, e quantas mensagens cada thread tirou da fila (chamadas vazias, os ids mais frequentes). Foi o que mostrou o Roblox Studio girando 400 mil `PeekMessage` vazios por segundo. Também mostra o mouse em raw input (eventos por segundo, quantos foram somados a um `WM_INPUT` ainda não lido, a maior pausa entre dois, as contagens por segundo) e quanto tempo o `WM_INPUT` esperou na fila até a thread o tirar.
- `WB_PROF=<dir>`: profiler por amostragem. `SIGPROF` a cada ms de CPU grava o RIP da thread que estava rodando; a cada 2 s as amostras vão para `<dir>/prof.<pid>` em linhas `tid pc`. Os endereços se resolvem com `/proc/<pid>/maps` (ELF) e com o diretório de exports das imagens PE.
- `WB_PTRACER=1`: deixa qualquer processo do usuário se anexar (`PR_SET_PTRACER_ANY`), para `gdb -p` e `eu-stack -p` funcionarem com `ptrace_scope=1` sem ser o pai.
