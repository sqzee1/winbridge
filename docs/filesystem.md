# Prefixo, drives e arquivos

## O prefixo

Cada "máquina Windows" do WinBridge é uma pasta. O padrão é `~/.local/share/winbridge/default`, e `WB_PREFIX` escolhe outra.

```
<prefixo>/
├── .version                    versão do layout (para migrações futuras)
├── dosdevices/
│   ├── c: -> ../drive_c        C:\
│   ├── z: -> /                 Z:\ = o sistema de arquivos inteiro do Linux
│   └── d: -> /mnt/d            (exemplo: crie o link que quiser)
└── drive_c/
    ├── windows/system32/       as DLLs do WinBridge aparecem aqui
    ├── windows/temp/
    ├── ProgramData/  Program Files/  Program Files (x86)/
    └── users/<usuário>/{Desktop,Documents,Downloads,AppData/{Roaming,Local/Temp}}
```

O prefixo é criado no primeiro uso. Para mapear outro disco, crie um link: `ln -s /mnt/d ~/.local/share/winbridge/default/dosdevices/d:`.

## Caminhos

| Onde | O que acontece |
|---|---|
| `ntdll` (`path.c`) | DOS → NT: `C:\a\..\b` vira `\??\C:\b`; trata relativos ao diretório atual, `X:rel`, `\raiz`, `\\?\` e `\\.\`, e os nomes de dispositivo `NUL`, `CON` |
| host (`path.c`) | NT → Linux: `\??\X:\...` vira `dosdevices/x:/...`, procurando cada componente **sem diferenciar maiúsculas**; um último componente que não existe mantém a grafia do programa (para criar). `\??\C:\windows\system32\*.dll` vira a DLL interna do WinBridge; `NUL` vira `/dev/null` |

## Serviços NT de arquivo (host, `file.c`)

`NtCreateFile` (todas as dispositions), `NtOpenFile`, `NtReadFile`/`NtWriteFile` (offset explícito, append, fim de pipe = `STATUS_PIPE_BROKEN`), `NtQueryInformationFile`/`NtSetInformationFile` (basic, standard, posição, fim de arquivo, nome, rename, disposition), `NtQueryAttributesFile`, `NtQueryFullAttributesFile`, `NtDeleteFile`, `NtFlushBuffersFile`, `NtQueryVolumeInformationFile` (dispositivo, volume, tamanho, atributos: "NTFS") e `NtQueryDirectoryFile` (6 classes, máscaras `* ? < > "`, ordem do NTFS sem diferenciar maiúsculas).

## Hora e versão: `KUSER_SHARED_DATA`

Uma página somente leitura em `0x7FFE0000`, igual à do Windows. Uma thread do host atualiza `SystemTime`, `InterruptTime`, `TickCount` e o fuso a cada 15,6 ms. Ela também traz `NtMajorVersion = 10` e `NtBuildNumber = 19045`. O `kernel32` lê a hora daí, como o Windows faz.

## Ambiente

O processo começa com um ambiente de Windows (`SystemRoot`, `TEMP`, `USERPROFILE`, `Path`, `ComSpec`…), não com o do Linux. Uma variável `WB_ENV_NOME=valor` no Linux vira `NOME=valor`. O bloco fica ordenado por nome em maiúsculas, como no Windows.

## Ainda falta

- Modos de compartilhamento (`ShareAccess`): todas as aberturas convivem.
- Locks de faixa de bytes, I/O assíncrono (`OVERLAPPED`), notificações de mudança de diretório.
- Nomes curtos 8.3, streams alternativos, links e reparse points.
- Regras de horário de verão do fuso (só o deslocamento atual).
- Prefixo compartilhado entre processos ao mesmo tempo: fica com o wbserver (fase 6).
