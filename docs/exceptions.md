# Exceções no WinBridge

## Falha de hardware → exceção Windows

```
código Windows faz *(int*)0 = 1
        │  SIGSEGV
        ▼
host: signal.c (stack alternativa da thread)
   ├─ o endereço da instrução está em memória do WinBridge (imagem ou VirtualAlloc)?
   │     não → bug do host: imprime e encerra
   ├─ monta CONTEXT + EXCEPTION_RECORD na stack Windows, abaixo de rsp
   │     (o Windows não tem red zone, então essa área está livre)
   └─ reescreve rip/rsp salvos → ntdll!KiUserExceptionDispatcher
        │  retorno do sinal
        ▼
ntdll: KiUserExceptionDispatcher → wb_dispatch_exception → RtlDispatchException
   ├─ handlers vetorizados (AddVectoredExceptionHandler)
   ├─ percorre os frames: RtlLookupFunctionEntry + RtlVirtualUnwind (.pdata/.xdata)
   │     language handler de cada frame: __C_specific_handler, __gxx_personality_seh0, ...
   ├─ o handler aceita → RtlUnwindEx(alvo): roda os __finally e destrutores, RtlRestoreContext
   └─ ninguém aceita → filtro top-level (SetUnhandledExceptionFilter) ou mensagem + encerra
```

| Sinal | Exceção |
|---|---|
| `SIGSEGV`/`SIGBUS` | `STATUS_ACCESS_VIOLATION` (info[0] = leitura 0 / escrita 1 / execução 8, info[1] = endereço) ou `STATUS_GUARD_PAGE_VIOLATION` |
| `SIGILL` | `STATUS_ILLEGAL_INSTRUCTION` / `STATUS_PRIVILEGED_INSTRUCTION` |
| `SIGFPE` | `STATUS_INTEGER_DIVIDE_BY_ZERO`, `STATUS_INTEGER_OVERFLOW`, `STATUS_FLOAT_*` |
| `SIGTRAP` | `STATUS_BREAKPOINT` (`Rip` aponta para o próprio `int3`) / `STATUS_SINGLE_STEP` |

## Exceções de software

`RaiseException` chama `RtlRaiseException`, que captura o contexto e reporta a exceção no endereço de quem chamou. O dispatch é o mesmo de cima. As exceções C++ do g++ (`throw`) entram por esse caminho: libgcc → `RaiseException` → `__gxx_personality_seh0` → `RtlUnwindEx`.

## Peças

| Arquivo | Conteúdo |
|---|---|
| `src/wbcore/signal.c` | handler de sinais e stacks alternativas |
| `src/wbcore/memory.c` | `PAGE_GUARD`: `PROT_NONE` até o primeiro toque, depois a proteção normal |
| `dlls/ntdll/context.S` | `RtlCaptureContext`, `RtlRestoreContext` (`iretq`), `NtContinue`, `KiUserExceptionDispatcher` |
| `dlls/ntdll/unwind.c` | `RtlLookupFunctionEntry` (inclui `RtlAddFunctionTable` para JIT), `RtlVirtualUnwind` (emulação de epílogo, códigos de prólogo, info encadeada) |
| `dlls/ntdll/except.c` | dispatcher, handlers vetorizados, `RtlRaiseException`, `RtlUnwindEx`, `__C_specific_handler`, filtro top-level |

## Ainda falta

- Stack overflow (`STATUS_STACK_OVERFLOW`): hoje é fatal, porque não sobra stack para despachar.
- Exceções aninhadas e unwinds colididos.
- `longjmp` com unwind SEH: hoje ele restaura direto, sem rodar os `__finally` do caminho.
- Consolidação de frames do C++ MSVC (`STATUS_UNWIND_CONSOLIDATE`) está implementada de forma simples. Rethrow dentro de `catch` do MSVC será validado com apps reais.
- Handlers de continuação vetorizados.
