# COM, WinRT e UUIDs (fase 8e)

O mínimo de COM e WinRT que o Studio, o Qt e o Chromium tocam, sem Wine. Não há marshalling entre processos, nem catálogo de classes, nem servidor RPC: o que um programa pergunta recebe a resposta que um Windows sem aquele componente daria, e os caminhos Win32 dos frameworks seguem em frente.

## Camadas

| Onde | O que faz |
|---|---|
| `dlls/ole32/ole32.c` | apartamentos (`CoInitializeEx`/`CoUninitialize` por TLS, o primeiro STA vira o *main STA*), alocador de tarefas, `CoCreateGuid`, clipboard OLE sobre o clipboard do `user32`. `CoCreateInstance` não acha nada (`REGDB_E_CLASSNOTREG`) |
| `dlls/ole32/com.c` | strings de GUID (`CLSIDFromString`, `IIDFromString`, `StringFromCLSID`/`IID`), `CoGetApartmentType`, uso do MTA, contexto de objeto (`CoGetObjectContext`, `CoGetContextToken`, `IComThreadingInfo`), `CoSetProxyBlanket`/`CoInitializeSecurity`, o free-threaded marshaler, streams entre threads, `PropVariantClear` |
| `dlls/combase/` | `HSTRING`, `Ro*`, erros restritos; os nomes `Co*` são forwarders para o `ole32` |
| `dlls/rpcrt4/` | só os helpers de UUID: `UuidCreate` (v4 pelo RNG do host), comparação, hash, conversão de/para string |
| `dlls/oleaut32/` | `OleCreatePropertyFrame(Indirect)` como `E_NOTIMPL` (o Studio importa por ordinal, 416/417) |

O loader manda `api-ms-win-core-winrt-*` para o `combase` (`normalize()` em `dlls/ntdll/ldr.c`; `tools/missing_imports.py` faz o mesmo).

## HSTRING

Um `HSTRING` é um ponteiro para um cabeçalho de 24 bytes (`flags`, `len`, `buf`, `refs`), do tamanho do `HSTRING_HEADER` do SDK. A string vazia é `NULL`, e `WindowsGetStringRawBuffer(NULL)` devolve `L""`.

- `WindowsCreateString` aloca cabeçalho e texto num bloco só, terminado em zero.
- `WindowsCreateStringReference` usa o `HSTRING_HEADER` do chamador e aponta para o texto dele; nada é alocado. Duplicar uma referência copia; duplicar uma string normal só incrementa a contagem e devolve o mesmo ponteiro, como no Windows.
- `WindowsPreallocateStringBuffer` dá um buffer gravável; `WindowsPromoteStringBuffer` o transforma em string.
- Comparação ordinal (-1/0/1), concat, substring (`E_BOUNDS` fora do intervalo), trim, `WindowsStringHasEmbeddedNull`.

## Runtime WinRT

- `RoInitialize(SINGLETHREADED/MULTITHREADED)` é `CoInitializeEx` com o apartamento correspondente; `RoUninitialize` é `CoUninitialize`.
- `RoGetActivationFactory` acha só as fábricas que o próprio processo registrou com `RoRegisterActivationFactories`. Para todo o resto responde `REGDB_E_CLASSNOTREG`, e `CO_E_NOTINITIALIZED` antes do `RoInitialize`. `RoActivateInstance` chama `ActivateInstance` (slot 6) da fábrica.
- Erros restritos: `Set`/`GetRestrictedErrorInfo` guardam um ponteiro por thread; o `Get` passa a posse e esvazia. `RoOriginateError` e família só devolvem se o `HRESULT` é falha (não criam objeto de erro). `RoFailFastWithErrorContext` termina o processo.

## Marshalling dentro do processo

Não existe proxy nem stub. O free-threaded marshaler (`CoCreateFreeThreadedMarshaler`) é um `IUnknown` interno agregável que expõe `IMarshal`, suficiente para o objeto se declarar agile. `CoMarshalInterThreadInterfaceInStream` grava o ponteiro num `IStream` mínimo e `CoGetInterfaceAndReleaseStream` faz `QueryInterface` nele na outra thread: num processo só, com objetos agile, é o mesmo que o Windows faz. `CoMarshalInterface`/`CoUnmarshalInterface` para fora do processo respondem `E_NOTIMPL`.

## Teste

`tests/com_basic.c` (44 checks): HSTRING (criação, referência, duplicação, comparação, concat, substring, buffer), `RoInitialize`, a falta de classe antes e depois do init, `RoOriginateError`, `GetRestrictedErrorInfo` vazio, strings de GUID, `CoGetApartmentType` no MTA, FTM, stream de interface atravessando threads, `PropVariantClear` e os UUIDs do `rpcrt4`. A saída é idêntica à do Windows 11 nativo, normal e relocado.

## Depois

- Classes WinRT reais (por exemplo `Windows.UI.ViewManagement.UISettings`, que o Chromium consulta) entram quando um alvo precisar delas; até lá o programa vê a classe como não registrada.
- Servidores COM fora do processo e marshalling padrão ficam fora de escopo enquanto nenhum alvo pedir.
