# Fase 10, parte 1: job objects e imports de carga do Code.exe

Este arquivo registra o escopo da parte 1 da fase 10. Ele foi escrito depois que a fase
inteira fechou: a parte 1 corresponde ao commit `d633b41` ("feat: job objects and VS Code
load-time imports") e o restante da fase veio nos commits seguintes (DirectWrite, janelas
entre processos, ANGLE e o fechamento em [PLANO.md](PLANO.md) e no topo do
[README.md](../README.md)). Nada de código foi alterado nesta revisão; o estado abaixo foi
conferido contra o HEAD.

## Job objects

Ligados de ponta a ponta:

- `src/wbcore/job.c` entrou no host (`Makefile`), com `WB_OBJ_JOB` no enum de
  `wbcore.h`, `struct wb_job *job` na união do objeto, `wb_job_destroy` no
  `wb_obj_release` e `wb_job_on_child` chamado no fim de `wb_NtWbCreateProcess`
  ([processes.md](processes.md#job-objects-fase-10)).
- Serviços NT 137–143 em `spec/ntsvc.spec`: `NtCreateJobObject`, `NtOpenJobObject`,
  `NtAssignProcessToJobObject`, `NtTerminateJobObject`, `NtIsProcessInJob`,
  `NtQueryInformationJobObject`, `NtSetInformationJobObject`. Os exports do ntdll e os
  aliases `Zw*` saem do gerador.
- kernel32 (`dlls/kernel32/procx.c`): `CreateJobObjectW/A`, `OpenJobObjectW`,
  `AssignProcessToJobObject`, `TerminateJobObject`, `IsProcessInJob`,
  `QueryInformationJobObject`, `SetInformationJobObject`.
- O job guarda referências aos objetos de processo. Um processo atribuído ao job do
  próprio processo faz os filhos seguintes entrarem nele sozinhos (`wb_job_on_child`).
  `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` mata os membros vivos quando o último handle fecha;
  `TerminateJobObject` mata todos com o código pedido. `QueryInformationJobObject` cobre
  contabilidade básica e de I/O (tempos em 0), limites básicos e estendidos, restrições de
  UI e a lista de pids; `SetInformationJobObject` aceita limites, restrições e a porta de
  completion associada (sem postar mensagens).
- Teste `tests/job_basic.c` (23 checks, `tests/expected/job_basic.out`): limites lidos de
  volta, buffer curto recusado, atribuição do filho, lista de pids, contabilidade,
  `KILL_ON_JOB_CLOSE` matando o filho, `TerminateJobObject` com o código de saída e um
  filho criado por um membro entrando no job automaticamente.

Limites conhecidos (documentados em `docs/processes.md`):

- O job vive só no processo que o criou. O nome é aceito, mas não é compartilhado pelo
  wbserver, então `OpenJobObject` de outro processo não acha o objeto.
- Os limites são guardados e devolvidos; o único que age é o
  `KILL_ON_JOB_CLOSE`. Memória, CPU, tempo e limites de UI não são impostos.
- Nada é postado na porta de completion associada ao job.
- `CREATE_BREAKAWAY_FROM_JOB` não chega ao host: `wb_job_on_child` é chamado com
  `breakaway = 0`, então um filho sempre entra no job do pai.
- Um processo que entra num job pelo `AssignProcessToJobObject` de outro processo não
  repassa o job aos netos; só o processo atual marca `self_job`.

## Imports de carga do Code.exe

`tools/missing_imports.py` sobre `~/vscode/Code.exe` (sem `-d`): **0 imports de carga
faltando**. A lista da tarefa foi atendida assim, por DLL:

| DLL | O que entrou |
|---|---|
| ntdll | `LdrLockLoaderLock`/`LdrUnlockLoaderLock` reais, no mesmo lock do loader (`ldr.c`) |
| kernel32 | job objects; `CreateRemoteThread`/`Ex` (só o processo atual; outro dá `ERROR_ACCESS_DENIED`), `VirtualAllocEx`/`FreeEx`/`ProtectEx` delegando aos `Nt*`, `VirtualLock`/`Unlock`/`DiscardVirtualMemory` otimistas, prioridade e boosts plausíveis, `Get/SetProcessInformation` e políticas de mitigação aceitas sem efeito, `GetProcessHandleCount`/`IoCounters`/`Query*CycleTime`, `QueryFullProcessImageNameW` (processo atual), `GetProductInfo`, funções de pacote devolvendo `APPMODEL_ERROR_NO_PACKAGE`, power request como evento, heaps, PSAPI (`K32EnumProcessModules`, `K32GetModuleBaseNameW`, `K32GetModuleInformation`, `K32GetPerformanceInfo`, `K32QueryWorkingSetEx`), `LockFile`/`UnlockFile`, `NeedCurrentDirectoryForExePathW`, `ReOpenFile`, `RegisterApplicationRestart` (sucesso), `ResolveLocaleName`, `EnumResourceNamesW`, `GetPrivateProfileStringW` (leitura real de INI) e a família de porta serial falhando com `ERROR_INVALID_HANDLE` |
| crypt32 | cadeia/mensagem/objeto de certificado recusados com `CRYPT_E_NOT_FOUND`/`CRYPT_E_NO_MATCH` (`chain.c`) |
| winmm | 18 funções de MIDI (`midi.c`): zero dispositivos, abertura recusada com `MMSYSERR_BADDEVICEID`; operações em handle inexistente com `MMSYSERR_INVALHANDLE` |
| ws2_32 | `WSALookupServiceBeginW`/`NextW`/`EndW` e `WSAServiceW`: sem provedor, `WSASERVICE_NOT_FOUND`/`WSA_E_NO_MORE` |
| advapi32 | ETW (`EventRegister`, `EventUnregister`, `EventWriteTransfer`): sucesso sem fazer nada |
| oleaut32 | ordinal 313 é `VarBstrCat` (já implementado); não era `VarDateFromUdateEx` |
| cfgmgr32 | DLL nova (`dlls/cfgmgr32`): árvore de dispositivos vazia; tudo devolve `CR_NO_SUCH_DEVNODE` (lista de IDs vazia tem tamanho 1) |

Ficaram **stub** (comportamento plausível, sem efeito real): ETW, MIDI, WSALookup,
cadeias de certificado, porta serial, políticas de mitigação/prioridade, power requests e
a árvore de dispositivos do cfgmgr32. `GetPrivateProfileStringW`, `VarBstrCat`, o lock do
loader, os jobs, o PSAPI e a leitura de INI são implementações reais dentro do que o host
expõe.

Fora do escopo desta parte (e fechado depois): os imports **delay-load** do Code.exe
(`tools/missing_imports.py -d` ainda lista 177 em 31 DLLs, quase todas de componentes
opcionais como ffmpeg, HID, Bluetooth, impressão e WMI) e o `dwrite.dll`, que veio no
commit `28cbf0e` com o back-end no host (`WB_UNIX_DWRITE`, fontconfig/FreeType).

## Verificação

- `make -j8` (com `DXVK_SRC`/`DXVK_BUILD`): sem erros, avisos ou símbolos indefinidos.
- `make test`: rc=0, todas as linhas `== ...` com `output=ok` (incluindo `job_basic` nos
  modos normal e relocado).
- `python3 tools/missing_imports.py -l ~/vscode/Code.exe`: 0 faltando.

Com isso o escopo da parte 1 está completo; a fase 10 seguiu para DirectWrite, janelas
entre processos e o workbench do VS Code, já registrados em [PLANO.md](PLANO.md),
[gui.md](gui.md), [ipc.md](ipc.md) e [processes.md](processes.md).
