# Registro

## Onde fica

| Raiz NT | Win32 | Arquivo |
|---|---|---|
| `\REGISTRY\MACHINE` | `HKEY_LOCAL_MACHINE` | `<prefixo>/system.reg` |
| `\REGISTRY\USER\S-1-5-21-0-0-0-1000` | `HKEY_CURRENT_USER` | `<prefixo>/user.reg` |
| `\REGISTRY\MACHINE\SOFTWARE\CLASSES` | `HKEY_CLASSES_ROOT` | (dentro de `system.reg`) |

O registro vive no host (`src/wbcore/registry.c`), no papel do configuration manager do kernel do Windows, e é exposto pelos serviços `NtCreateKey`, `NtOpenKey(Ex)`, `NtQueryValueKey`, `NtSetValueKey`, `NtEnumerateKey`, `NtEnumerateValueKey`, `NtQueryKey`, `NtDeleteKey`, `NtDeleteValueKey` e `NtFlushKey`. O `advapi32.dll` (PE) implementa a API `Reg*` por cima deles, como no Windows.

- Os nomes guardam a grafia, mas a comparação ignora maiúsculas e minúsculas.
- Subchaves são enumeradas em ordem; valores, na ordem de criação.
- As chaves voláteis (`REG_OPTION_VOLATILE`) nunca vão para o disco.
- O registro mora no **wbserver** ([ipc.md](ipc.md)): todos os processos do prefixo veem as mesmas chaves na hora, sem precisar de flush, e só o servidor grava os arquivos. Os hives são carregados no primeiro acesso e gravados no `RegFlushKey`, quando um processo cliente termina e quando o servidor encerra, com arquivo temporário e `rename`.

### Gravação preguiçosa (fase 9c)

O wbserver grava o registro 2 s depois da primeira mudança enquanto há clientes, além de na saída e no `NtFlushKey`. Antes, um processo morto com `kill -9` levava junto o refresh token que o Studio rotaciona no `Cred*` (`HKCU\Software\WinBridge\Credentials`) e o login seguinte dava "Token has been revoked".

## Formato do arquivo

Texto legível, uma seção por chave, com caminho relativo à raiz do hive e a data da última escrita (100 ns desde 1601):

```
WINBRIDGE REGISTRY 1

[Software\Microsoft\Windows NT\CurrentVersion] 134404734933606250
"ProductName"=sz:"Windows 10 Pro"
"CurrentMajorVersionNumber"=dword:0000000a
"Path"=expand:"%SystemRoot%\\system32"
@=sz:"valor padrão"
"Blob"=hex(3):01,02,ff
```

Tipos: `sz`, `expand`, `dword`, `qword` e `hex(tipo)` para o resto (binário, multi-sz, strings sem NUL). Strings são guardadas em UTF-16 na memória, como no Windows, e escritas em UTF-8 com escapes `\\ \" \n \r`.

## Conteúdo de uma máquina nova

- `HKLM\Software\Microsoft\Windows NT\CurrentVersion`: Windows 10 Pro, 22H2, build 19045 (UBR 3803).
- `HKLM\Software\Microsoft\Windows\CurrentVersion`: pastas de programas.
- `HKLM\System\CurrentControlSet\Control\ComputerName` e `Session Manager\Environment`.
- `HKLM\Hardware\Description\System\CentralProcessor\N`: nome real da CPU (`/proc/cpuinfo`), MHz, fabricante.
- `HKCU\Environment` (`TEMP`/`TMP`), `HKCU\Control Panel\International` (en-US).

## Versão do Windows (decisão D8)

`GetVersion`, `GetVersionEx`, `RtlGetVersion` e `VerifyVersionInfo` informam **10.0.19045** a todos os programas. A versão sai do `KUSER_SHARED_DATA`.

## Ainda falta

- Descritores de segurança, links simbólicos, `RegNotifyChangeKeyValue`, a visão `Wow6432Node` (32 bits) e a mescla `HKCU\Software\Classes` + `HKLM` em `HKEY_CLASSES_ROOT`.
- O resto do `advapi32` (tokens, segurança, criptografia, serviços) entra conforme os apps-alvo pedirem.
